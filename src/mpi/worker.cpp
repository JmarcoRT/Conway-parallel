#include "core/engines/mpi.hpp"
#include "core/engines/openmp.hpp"
#include "mpi/counts.hpp"
#include "mpi/local_state.hpp"
#include "mpi/protocol.hpp"
#include <mpi.h>
#include <omp.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/prctl.h>
#include <poll.h>
#include <unistd.h>
#include <signal.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <charconv>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>

namespace {
using namespace conway;
using namespace conway::mpi;
using Clock=std::chrono::steady_clock;
auto deadline() { return Clock::now()+std::chrono::seconds(30); }
std::uint64_t number(const std::string& text) {
    std::uint64_t value{};
    const auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),value);
    if(error!=std::errc{} || end!=text.data()+text.size()) throw std::runtime_error("invalid numeric argument");
    return value;
}
void require(bool ok,const char* message) { if(!ok) throw std::runtime_error(message); }
wire::Bytes run_batch(core::GameState& state,const RowPartition& part,std::uint64_t steps,bool hybrid) {
    std::array<int,2> localThreads{std::numeric_limits<int>::max(),0};
    std::vector<int> threads(hybrid && part.rank==0?2*part.size:0);
    MPI_Barrier(MPI_COMM_WORLD); // Preparation excluded.
    const double start=MPI_Wtime();
    if(hybrid) {
        for(std::uint64_t i=0;i<steps;++i) {
            core::step_mpi_openmp(state,part,MPI_COMM_WORLD);
            const int observed=core::last_openmp_team_size();
            localThreads[0]=std::min(localThreads[0],observed);
            localThreads[1]=std::max(localThreads[1],observed);
        }
    } else {
        for(std::uint64_t i=0;i<steps;++i) core::step_mpi(state,part,MPI_COMM_WORLD);
    }
    MPI_Barrier(MPI_COMM_WORLD); // Completion included.
    const double localMs=(MPI_Wtime()-start)*1000.0;
    const double maximumMs=core::maximum_rank_milliseconds(localMs,MPI_COMM_WORLD);
    if(hybrid)
        MPI_Gather(localThreads.data(),2,MPI_INT,threads.data(),2,MPI_INT,0,MPI_COMM_WORLD);
    wire::Bytes response;
    if(part.rank==0) {
        char runtime[MPI_MAX_LIBRARY_VERSION_STRING]; int length=0;
        MPI_Get_library_version(runtime,&length);
        while(length>0 && runtime[length-1]=='\0') --length;
        wire::put(response,std::bit_cast<std::uint64_t>(maximumMs));
        wire::put(response,state.generation); wire::put(response,part.size);
        wire::put(response,length);
        response.insert(response.end(),runtime,runtime+length);
        for(int count:threads) wire::put(response,count);
    }
    return response;
}
using Control=std::array<std::uint64_t,7>;

// Fields after the operation type. Throws before anything is broadcast.
void parse_load(const wire::Frame& request,Control& control) {
    std::size_t offset=0;
    control[1]=wire::get(request.payload,offset);
    control[2]=wire::get(request.payload,offset);
    control[3]=wire::get(request.payload,offset);
    require(control[1]<=SIZE_MAX && control[2]<=SIZE_MAX && control[3]<=SIZE_MAX,"dimension overflow");
    const auto count=checked_cell_count(control[1],control[2]);
    require(count<=wire::maxPayload-32 && request.payload.size()-offset==count &&
        std::all_of(request.payload.begin()+offset,request.payload.end(),[](auto c){return c<=1;}),"invalid board payload");
}

void parse_advance(const wire::Frame& request,const std::optional<core::GameState>& state,Control& control) {
    std::size_t offset=0;
    require(state.has_value(),"load a board first");
    control[4]=wire::get(request.payload,offset);
    if(request.type==wire::RunBatch)
        require(wire::get(request.payload,offset)==state->generation,"unexpected batch generation");
    require(offset==request.payload.size() && control[4]>0 && control[4]<=100000 &&
        control[4]<=SIZE_MAX-state->generation,"invalid advance payload");
}

TraceRequest trace_selection(const Control& control) {
    return {static_cast<std::size_t>(control[4]),static_cast<std::size_t>(control[5]),static_cast<std::size_t>(control[6])};
}

class Worker {
public:
    Worker(int rank,int size,std::uint64_t session,int threads)
        : rank_(rank),size_(size),session_(session),threads_(threads),hybrid_(threads>0),counts_(size),offsets_(size) {}

    int run(const char* socketPath) {
        announce(socketPath);
        for(;;) {
            // Only rank 0 parses IPC. It validates fully before broadcasting an
            // operation, so invalid requests never strand ranks inside a collective.
            Control control{};
            wire::Frame request;
            if(rank_==0) next_request(request,control);
            MPI_Bcast(control.data(),control.size(),MPI_UINT64_T,0,MPI_COMM_WORLD);
            if(control[0]==wire::Close) {
                closeRequest_=request.type==wire::Close ? request.request : 0;
                break;
            }
            auto response=execute(request,control);
            // Acknowledge completion on ALL ranks, including allocations after Scatter.
            MPI_Barrier(MPI_COMM_WORLD);
            if(rank_==0) reply(request,control,std::move(response));
        }
        finish();
        return 0;
    }

private:
    void announce(const char* socketPath) {
        std::vector<int> pids(size_);
        const int pid=getpid();
        MPI_Gather(&pid,1,MPI_INT,pids.data(),1,MPI_INT,0,MPI_COMM_WORLD);
        if(rank_!=0) return;
        fd_=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);
        require(fd_>=0,"worker socket failed");
        sockaddr_un address{}; address.sun_family=AF_UNIX;
        require(std::strlen(socketPath)<sizeof(address.sun_path),"worker socket path too long");
        std::strcpy(address.sun_path,socketPath);
        require(connect(fd_,reinterpret_cast<sockaddr*>(&address),sizeof(address))==0,"worker connection failed");
        wire::Bytes ready; wire::put(ready,size_);
        for(auto id:pids) wire::put(ready,id);
        wire::send(fd_,{wire::Ready,session_,0,std::move(ready)},deadline());
    }

    // Rank 0. Leaves a validated operation in control, or Close when the channel is lost.
    void next_request(wire::Frame& request,Control& control) {
        for(;;) {
            try {
                receive(request);
                parse(request,control);
                lastRequest_=request.request;
                return;
            } catch(const std::exception& error) {
                // EOF/protocol failure means shutdown; a parsed but invalid
                // request gets an error, then the client decides whether to close.
                if(request.request && request.session==session_) {
                    const std::string message=error.what();
                    try { wire::send(fd_,{wire::Error,session_,request.request,{message.begin(),message.end()}},operationDeadline_); }
                    catch(...) { control[0]=wire::Close; return; }
                    request={};
                    continue;
                }
                // No parsed request means ERROR cannot be addressed safely.
                // Keep the rejection in stderr for the supervising client.
                std::cerr<<"MPI worker protocol rejection: "<<error.what()<<'\n';
                control[0]=wire::Close; return;
            }
        }
    }

    void receive(wire::Frame& request) {
        // Idle sessions may wait indefinitely, but once the first
        // byte arrives the ENTIRE frame/operation gets one deadline.
        pollfd input{fd_,POLLIN,0};
        int ready=0;
        do { ready=poll(&input,1,-1); } while(ready<0 && errno==EINTR);
        require(ready>0,"worker poll failed");
        operationDeadline_=deadline();
        request=wire::receive(fd_,operationDeadline_,{},[&](const auto& header,auto){
            require(header.session==session_ && header.request>lastRequest_,"invalid request identity");
            require(header.type==wire::Load || header.type==wire::Advance ||
                    header.type==wire::TraceStep || header.type==wire::HybridTraceStep || header.type==wire::Snapshot || header.type==wire::Close || header.type==wire::RunBatch,"unknown operation");
        });
    }

    void parse(const wire::Frame& request,Control& control) const {
        control[0]=request.type;
        if(request.type==wire::Load) parse_load(request,control);
        else if(request.type==wire::Advance || request.type==wire::RunBatch) parse_advance(request,state_,control);
        else if(request.type==wire::TraceStep || request.type==wire::HybridTraceStep) parse_trace(request,control);
        else if(request.type==wire::Snapshot || request.type==wire::Close) {
            require(request.payload.empty(),"unexpected payload");
            require(request.type==wire::Close || state_.has_value(),"load a board first");
        } else throw std::runtime_error("unknown operation");
    }

    void parse_trace(const wire::Frame& request,Control& control) const {
        std::size_t offset=0;
        require(hybrid_==(request.type==wire::HybridTraceStep),"trace mode does not match worker");
        require(state_.has_value(),"load a board first");
        control[4]=wire::get(request.payload,offset);
        control[5]=wire::get(request.payload,offset);control[6]=wire::get(request.payload,offset);
        require(offset==request.payload.size() && control[4]<=SIZE_MAX && control[5]<=SIZE_MAX && control[6]<=SIZE_MAX,
            "invalid trace request");
        require(control[4]==state_->generation,"unexpected trace generation");
        (void)trace_payload_size(width_,height_,size_,trace_selection(control),threads_);
    }

    // Collective. The returned payload is meaningful on rank 0.
    wire::Bytes execute(const wire::Frame& request,const Control& control) {
        if(control[0]==wire::Load) load(request,control);
        else if(control[0]==wire::Advance) advance(control[4]);
        else if(control[0]==wire::TraceStep || control[0]==wire::HybridTraceStep) return trace(control);
        else if(control[0]==wire::RunBatch) return run_batch(*state_,part_,control[4],hybrid_);
        else if(control[0]==wire::Snapshot) return snapshot();
        return {};
    }

    void load(const wire::Frame& request,const Control& control) {
        width_=control[1]; height_=control[2];
        part_=partition_rows(height_,size_,rank_);
        for(int r=0;r<size_;++r) {
            const auto p=partition_rows(height_,size_,r);
            counts_[r]=static_cast<int>(p.rowCount*width_);
            offsets_[r]=static_cast<int>(p.firstRow*width_);
        }
        std::vector<std::uint8_t> rows(part_.rowCount*width_);
        MPI_Scatterv(rank_==0?request.payload.data()+24:nullptr,counts_.data(),offsets_.data(),MPI_UINT8_T,
                     rows.data(),static_cast<int>(rows.size()),MPI_UINT8_T,0,MPI_COMM_WORLD);
        state_=make_local_state_from_rows(width_,part_,rows);
        state_->generation=control[3];
    }

    void advance(std::uint64_t steps) {
        for(std::uint64_t i=0;i<steps;++i) {
            if(hybrid_) core::step_mpi_openmp(*state_,part_,MPI_COMM_WORLD);
            else core::step_mpi(*state_,part_,MPI_COMM_WORLD);
        }
    }

    static void agree(int ready,const char* message) {
        int allReady=0;
        MPI_Allreduce(&ready,&allReady,1,MPI_INT,MPI_MIN,MPI_COMM_WORLD);
        require(allReady,message);
    }

    wire::Bytes trace(const Control& control) {
        const auto selection=trace_selection(control);
        wire::Bytes response;
        RankStepTrace capture;
        std::vector<int> traceCounts,traceOffsets;
        int ready=1;
        // Allocate the snapshots and gather target BEFORE evolution. Every
        // rank reaches this agreement even if one allocation fails.
        try {
            capture=prepare_rank_trace(width_,part_,selection,threads_);
            traceCounts.resize(size_);traceOffsets.resize(size_);
            int offset=0;
            for(int r=0;r<size_;++r) {
                traceOffsets[r]=offset;
                traceCounts[r]=static_cast<int>(rank_trace_payload_size(width_,partition_rows(height_,size_,r),selection,threads_));
                offset+=traceCounts[r];
            }
            if(rank_==0) response.resize(trace_payload_size(width_,height_,size_,selection,threads_));
        } catch(const std::exception& e) {
            std::cerr<<"MPI trace preparation rank "<<rank_<<": "<<e.what()<<'\n';ready=0;
        }
        agree(ready,"MPI trace: capture preparation failed");
        const auto globalAlive=hybrid_?core::step_mpi_openmp(*state_,part_,MPI_COMM_WORLD,&capture):
            core::step_mpi(*state_,part_,MPI_COMM_WORLD,&capture);
#ifdef CONWAY_MPI_TRACE_FAIL_AFTER_STEP
        // Compiled only into the dedicated failure-injection test worker.
        if(rank_==0) throw std::runtime_error("injected trace failure after generation "+std::to_string(state_->generation));
#endif
        wire::Bytes record;
        ready=1;
        try {record=encode_rank_trace(capture,width_,selection);}
        catch(const std::exception& e) {
            std::cerr<<"MPI trace encoding rank "<<rank_<<": "<<e.what()<<'\n';ready=0;
        }
        agree(ready,"MPI trace: capture encoding failed");
        const unsigned long long localBefore=capture.aliveBefore;unsigned long long globalBefore=0;
        MPI_Reduce(&localBefore,&globalBefore,1,MPI_UNSIGNED_LONG_LONG,MPI_SUM,0,MPI_COMM_WORLD);
        MPI_Gatherv(record.data(),static_cast<int>(record.size()),MPI_UINT8_T,
            rank_==0?response.data()+72:nullptr,traceCounts.data(),traceOffsets.data(),MPI_UINT8_T,0,MPI_COMM_WORLD);
        if(rank_==0) write_trace_header(control,globalBefore,globalAlive,response);
        return response;
    }

    void write_trace_header(const Control& control,std::uint64_t aliveBefore,std::uint64_t aliveAfter,
                            wire::Bytes& response) const {
        wire::Bytes header;
        for(auto v:{std::uint64_t(width_),std::uint64_t(height_),control[4],control[4]+1,
            aliveBefore,aliveAfter,control[5],control[6],std::uint64_t(size_)}) wire::put(header,v);
        std::copy(header.begin(),header.end(),response.begin());
        (void)decode_step_trace(response,threads_); // Audit the assembled real capture before publishing.
    }

    wire::Bytes snapshot() const {
        auto rows=pack_local_rows(*state_);
        std::vector<std::uint8_t> board(rank_==0?width_*height_:0);
        MPI_Gatherv(rows.data(),static_cast<int>(rows.size()),MPI_UINT8_T,
                    board.data(),counts_.data(),offsets_.data(),MPI_UINT8_T,0,MPI_COMM_WORLD);
        unsigned long long local=state_->aliveCount,alive=0;
        MPI_Reduce(&local,&alive,1,MPI_UNSIGNED_LONG_LONG,MPI_SUM,0,MPI_COMM_WORLD);
        wire::Bytes response;
        if(rank_==0) {
            wire::put(response,width_); wire::put(response,height_);
            wire::put(response,state_->generation); wire::put(response,alive);
            response.insert(response.end(),board.begin(),board.end());
        }
        return response;
    }

    void reply(const wire::Frame& request,const Control& control,wire::Bytes response) const {
        auto type=wire::Reply;
        if(control[0]==wire::TraceStep) type=wire::TraceResult;
        else if(control[0]==wire::HybridTraceStep) type=wire::HybridTraceResult;
        else if(control[0]==wire::RunBatch) type=wire::BatchResult;
        // The operation may outlast the transfer deadline; the client bounds it.
        wire::send(fd_,{type,session_,request.request,std::move(response)},deadline());
    }

    void finish() {
        MPI_Finalize();
        if(rank_==0) {
            if(closeRequest_) {
                try { wire::send(fd_,{wire::Closed,session_,closeRequest_,{}},operationDeadline_); } catch(...) {}
            }
            ::close(fd_);
        }
    }

    const int rank_,size_;
    const std::uint64_t session_;
    const int threads_;
    const bool hybrid_;
    int fd_{-1};
    std::optional<core::GameState> state_;
    RowPartition part_;
    std::size_t width_=0,height_=0;
    std::vector<int> counts_,offsets_;
    std::uint64_t lastRequest_=0,closeRequest_=0;
    Clock::time_point operationDeadline_=Clock::time_point::max();
};
}
int main(int argc,char** argv) {
    // Also stop if the local runtime parent disappears during launcher failure.
    const auto parent=getppid();
    prctl(PR_SET_PDEATHSIG,SIGKILL);
    if(getppid()!=parent) return 2;
    int threads=0;
    std::uint64_t session=0;
    try {
        require((argc==5 || argc==7) && std::string(argv[1])=="--socket" &&
                std::string(argv[3])=="--session","invalid worker arguments");
        session=number(argv[4]);
        if(argc==7) {
            require(std::string(argv[5])=="--threads","invalid worker arguments");
            const auto count=number(argv[6]);
            require(count>0 && count<=std::numeric_limits<int>::max(),"invalid OpenMP thread count");
            threads=static_cast<int>(count);
        }
    } catch(const std::exception& error) {
        std::cerr<<"MPI worker: "<<error.what()<<'\n';
        return 2;
    }
    const int required=threads>0?MPI_THREAD_FUNNELED:MPI_THREAD_SINGLE;
    int provided=0;
    if(MPI_Init_thread(&argc,&argv,required,&provided)!=MPI_SUCCESS) return 2;
    int rank=0,size=0;
    MPI_Comm_rank(MPI_COMM_WORLD,&rank); MPI_Comm_size(MPI_COMM_WORLD,&size);
    try {
        require(provided>=required,"MPI runtime does not provide the required thread level");
        if(threads>0) {
            omp_set_dynamic(0);
            omp_set_num_threads(threads);
        }
        return Worker(rank,size,session,threads).run(argv[2]);
    }
    catch(const std::exception& error) {
        std::cerr<<"MPI worker rank "<<rank<<": "<<error.what()<<'\n';
        MPI_Abort(MPI_COMM_WORLD,2);
        return 2;
    }
}
