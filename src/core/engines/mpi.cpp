#include "core/engines/mpi.hpp"
#include "core/engines/openmp.hpp"
#include "core/engines/sequential.hpp"
#include "mpi_detail.hpp"

#include <algorithm>
#include <climits>
#include <exception>
#include <limits>
#include <stdexcept>

namespace conway::core {
double maximum_rank_milliseconds(double local,MPI_Comm comm) {
    double maximum=0;
    MPI_Reduce(&local,&maximum,1,MPI_DOUBLE,MPI_MAX,0,comm);
    return maximum;
}

namespace {

// Collective: weighted slices must be consecutive and add up to the board.
bool covers_board(const mpi::RowPartition& part, MPI_Comm comm, int rank) {
    const unsigned long long rows = part.rowCount;
    unsigned long long before = 0, total = 0;
    MPI_Exscan(&rows, &before, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, comm);
    MPI_Allreduce(&rows, &total, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, comm);
    return total == part.globalHeight && part.firstRow == (rank == 0 ? 0 : before);
}

}

namespace detail {

bool valid_placement(const mpi::RowPartition& part, MPI_Comm comm) {
    int rank = 0, size = 0;
    MPI_Comm_rank(comm, &rank);
    MPI_Comm_size(comm, &size);
    const auto expected = mpi::partition_rows(part.globalHeight, size, rank);
    const bool placed = part.weighted ? covers_board(part, comm, rank)
        : part.firstRow == expected.firstRow && part.rowCount == expected.rowCount;
    return placed && part.rank == rank && part.size == size;
}

bool valid_partition(const GameState& s, const mpi::RowPartition& part, MPI_Comm comm) {
    const bool placed = valid_placement(part, comm);
    const auto maximum = std::numeric_limits<std::size_t>::max();
    const bool shape = part.globalHeight > 0 && s.width > 0 &&
        s.width <= static_cast<std::size_t>(INT_MAX) / part.globalHeight &&
        s.height <= maximum - 2 && s.stride == s.width + 2 &&
        s.stride <= maximum / (s.height + 2);
    return placed && shape && s.height == part.rowCount &&
        s.current.size() == s.stride * (s.height + 2) && s.next.size() == s.current.size();
}

bool all_valid(int valid, MPI_Comm comm) {
    int result = 0;
    MPI_Allreduce(&valid, &result, 1, MPI_INT, MPI_MIN, comm);
    return result != 0;
}

void exchange_halos(GameState& s, const mpi::RowPartition& part, MPI_Comm comm,
                    mpi::RankStepTrace* trace,const MpiWindowProbe* window) {
    // MPI_PROC_NULL leaves receive buffers untouched: explicitly clear them on
    // every step, including after swapping buffers from earlier generations.
    std::fill_n(s.current.data(), s.stride, 0);
    std::fill_n(s.current.data() + (s.height + 1) * s.stride, s.stride, 0);
    if (!part.empty()) {
        const int above = part.firstRow == 0 ? MPI_PROC_NULL : part.rank - 1;
        const int below = part.endRow() == part.globalHeight ? MPI_PROC_NULL : part.rank + 1;
        const int count = static_cast<int>(s.width);
        for(int tag=0;tag<2;++tag) {
            auto* send=s.current.data()+(tag==0?1:s.height)*s.stride+1;
            auto* receive=s.current.data()+(tag==0?s.height+1:0)*s.stride+1;
            auto* event=trace?&trace->exchanges[tag]:nullptr;
            if(event && !event->sent.empty()) std::copy_n(send,count,event->sent.begin());
            MPI_Status status;
            MPI_Sendrecv(send,count,MPI_UINT8_T,tag==0?above:below,tag,
                         receive,count,MPI_UINT8_T,tag==0?below:above,tag,comm,
                         trace?&status:MPI_STATUS_IGNORE);
            if(event && !event->received.empty()) {
                int received=0;MPI_Get_count(&status,MPI_UINT8_T,&received);
                if(received!=count || status.MPI_SOURCE!=event->receivedFrom || status.MPI_TAG!=tag)
                    throw std::runtime_error("MPI trace: unexpected receive status");
                std::copy_n(receive,count,event->received.begin());
            }
            if (window && !window->received[tag].empty())
                std::copy_n(receive + window->column, window->received[tag].size(),
                            window->received[tag].begin());
        }
    }
}

std::size_t global_population(std::size_t localAlive, MPI_Comm comm) {
    const unsigned long long local = localAlive;
    unsigned long long global = 0;
    MPI_Allreduce(&local, &global, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, comm);
    return static_cast<std::size_t>(global);
}

}

namespace {

using detail::all_valid;
using detail::exchange_halos;
using detail::global_population;
using detail::valid_partition;

void validate_step(const GameState& s, const mpi::RowPartition& part, MPI_Comm comm,
                   const mpi::RankStepTrace* trace,bool hybrid,const MpiWindowProbe* window) {
    // Validate collectively before any point-to-point exchange. Allocation and
    // complete input validation belong to initialization, not the step loop.
    int valid = valid_partition(s, part, comm) && s.generation < std::numeric_limits<std::size_t>::max();
    if(trace) {
        try {mpi::validate_prepared_rank_trace(*trace,s.width);} catch(const std::exception&) {valid=0;}
        valid=valid && trace->team.has_value()==hybrid && trace->partition.rank==part.rank && trace->partition.size==part.size &&
            trace->partition.globalHeight==part.globalHeight && trace->partition.firstRow==part.firstRow &&
            trace->partition.rowCount==part.rowCount && trace->generationBefore==s.generation;
    }
    if (window) {
        valid = valid && !trace && !part.empty() && window->column < s.width;
        for (const auto halo : window->received)
            valid = valid && halo.size() <= s.width - std::min(window->column, s.width);
        if (window->cell)
            valid = valid && window->cell->row > 0 && window->cell->row <= s.height &&
                window->cell->column > 0 && window->cell->column <= s.width;
    }
    if (!all_valid(valid, comm)) throw std::invalid_argument("step_mpi: estado o particion incompatible");
}

class RankTeamSink final : public StepTraceSink {
public:
    explicit RankTeamSink(mpi::RankTeam& team) : team_(team) {}
    void onStepComplete(StepTrace&& trace) override {
        team_.effective=trace.effective_threads;
        team_.workers.clear();
        for(const auto& worker:trace.workers)
            team_.workers.push_back({worker.thread_id,worker.first_row,worker.end_row});
        std::sort(team_.workers.begin(),team_.workers.end(),[](const auto& a,const auto& b) {return a.first<b.first;});
    }
private:
    mpi::RankTeam& team_;
};

template<bool hybrid>
std::size_t step_partition(GameState& s,const mpi::RowPartition& part,MPI_Comm comm,
                           mpi::RankStepTrace* trace,const MpiWindowProbe* window=nullptr) {
    validate_step(s,part,comm,trace,hybrid,window);
    const auto* currentAddress=s.current.data();
    const auto* nextAddress=s.next.data();
    if(trace) {
        std::copy(s.current.begin(),s.current.end(),trace->currentBefore.begin());
        trace->aliveBefore=s.aliveCount;
    }
    exchange_halos(s,part,comm,trace,window);
    if(trace) std::copy(s.current.begin(),s.current.end(),trace->currentWithHalos.begin());
    if constexpr(hybrid) {
        if(trace) {
            RankTeamSink sink(*trace->team);
            step_openmp(s,&sink);
        } else step_openmp(s);
    } else {
        step_sequential(s,kNoTrace,window?window->cell:trace && trace->cell?&*trace->cell:nullptr);
    }
    if(trace) {
        std::copy(s.current.begin(),s.current.end(),trace->currentAfter.begin());
        trace->generationAfter=s.generation;
        trace->aliveAfter=s.aliveCount;
        trace->buffersSwapped=s.current.data()==nextAddress && s.next.data()==currentAddress;
    }
    return global_population(s.aliveCount,comm);
}
}

std::size_t step_mpi(GameState& s,const mpi::RowPartition& part,MPI_Comm comm,
                     mpi::RankStepTrace* trace,MpiWindowProbe* window) {
    return step_partition<false>(s,part,comm,trace,window);
}

std::size_t step_mpi_openmp(GameState& s,const mpi::RowPartition& part,MPI_Comm comm,mpi::RankStepTrace* trace) {
    return step_partition<true>(s,part,comm,trace);
}

}
