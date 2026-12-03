#include "core/engines/mpi.hpp"
#include "core/engines/openmp.hpp"
#include "core/engines/sequential.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <exception>
#include <limits>
#include <new>
#include <stdexcept>

namespace conway::core {
double maximum_rank_milliseconds(double local,MPI_Comm comm) {
    double maximum=0;
    MPI_Reduce(&local,&maximum,1,MPI_DOUBLE,MPI_MAX,0,comm);
    return maximum;
}

namespace {

using TimingClock = std::chrono::steady_clock;

double milliseconds_since(TimingClock::time_point start) {
    return std::chrono::duration<double, std::milli>(TimingClock::now() - start).count();
}

bool valid_partition(const GameState& s, const mpi::RowPartition& part, MPI_Comm comm) {
    int rank = 0, size = 0;
    MPI_Comm_rank(comm, &rank);
    MPI_Comm_size(comm, &size);
    const auto expected = mpi::partition_rows(part.globalHeight, size, rank);
    const auto maximum = std::numeric_limits<std::size_t>::max();
    const bool shape = part.globalHeight > 0 && s.width > 0 &&
        s.width <= static_cast<std::size_t>(INT_MAX) / part.globalHeight &&
        s.height <= maximum - 2 && s.stride == s.width + 2 &&
        s.stride <= maximum / (s.height + 2);
    return shape && part.rank == rank && part.size == size &&
        part.firstRow == expected.firstRow && part.rowCount == expected.rowCount &&
        s.height == part.rowCount && s.current.size() == s.stride * (s.height + 2) &&
        s.next.size() == s.current.size();
}

bool all_valid(int valid, MPI_Comm comm) {
    int result = 0;
    MPI_Allreduce(&valid, &result, 1, MPI_INT, MPI_MIN, comm);
    return result != 0;
}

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

std::size_t global_population(const GameState& state, MPI_Comm comm) {
    const unsigned long long local = state.aliveCount;
    unsigned long long global = 0;
    MPI_Allreduce(&local, &global, 1, MPI_UNSIGNED_LONG_LONG, MPI_SUM, comm);
    return static_cast<std::size_t>(global);
}

} // namespace

namespace {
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
    return global_population(s,comm);
}
}

std::size_t step_mpi(GameState& s,const mpi::RowPartition& part,MPI_Comm comm,
                     mpi::RankStepTrace* trace,MpiWindowProbe* window) {
    return step_partition<false>(s,part,comm,trace,window);
}

std::size_t step_mpi_openmp(GameState& s,const mpi::RowPartition& part,MPI_Comm comm,mpi::RankStepTrace* trace) {
    return step_partition<true>(s,part,comm,trace);
}

namespace {

// Local block extended with `top`/`bottom` ghost rows on top of the owned rows.
// Rows 0 and height+1 of both buffers stay zero: they are never written.
struct GhostBlock {
    GameState state;
    std::size_t top{}, bottom{}, owned{};
};

GhostBlock make_ghost_block(const GameState& s, const mpi::RowPartition& part, std::size_t depth) {
    GhostBlock block;
    block.top = part.firstRow == 0 ? 0 : depth;
    block.bottom = part.endRow() == part.globalHeight ? 0 : depth;
    block.owned = s.height;
    auto& e = block.state;
    e.width = s.width;
    e.stride = s.stride;
    e.height = block.top + s.height + block.bottom;
    e.generation = s.generation;
    e.current.assign(e.stride * (e.height + 2), 0);
    e.next.assign(e.current.size(), 0);
    std::copy_n(s.current.data() + s.stride, s.height * s.stride,
                e.current.data() + (block.top + 1) * e.stride);
    return block;
}

// One message per neighbour and direction, all in flight at once: the
// exchange costs one network latency instead of two chained Sendrecv.
void exchange_ghosts(GhostBlock& block, const mpi::RowPartition& part, MPI_Comm comm) {
    auto& e = block.state;
    const auto rows = static_cast<int>(block.top ? block.top : block.bottom);
    if (!rows) return;
    const int count = rows * static_cast<int>(e.stride);
    auto* data = e.current.data();
    std::array<MPI_Request, 4> requests{MPI_REQUEST_NULL, MPI_REQUEST_NULL, MPI_REQUEST_NULL, MPI_REQUEST_NULL};
    constexpr int upTag = 40, downTag = 41;
    if (block.top) {
        const int above = part.rank - 1;
        MPI_Irecv(data + e.stride, count, MPI_UINT8_T, above, downTag, comm, &requests[0]);
        MPI_Isend(data + (block.top + 1) * e.stride, count, MPI_UINT8_T, above, upTag, comm, &requests[1]);
    }
    if (block.bottom) {
        const int below = part.rank + 1;
        const auto firstGhost = block.top + block.owned + 1;
        MPI_Irecv(data + firstGhost * e.stride, count, MPI_UINT8_T, below, upTag, comm, &requests[2]);
        MPI_Isend(data + (firstGhost - block.bottom) * e.stride, count, MPI_UINT8_T, below, downTag,
                  comm, &requests[3]);
    }
    MPI_Waitall(static_cast<int>(requests.size()), requests.data(), MPI_STATUSES_IGNORE);
}

std::size_t commit_owned_rows(const GhostBlock& block, GameState& s) {
    const auto& e = block.state;
    std::copy_n(e.current.data() + (block.top + 1) * e.stride, s.height * s.stride,
                s.current.data() + s.stride);
    std::size_t alive = 0;
    for (std::size_t r = 1; r <= s.height; ++r) {
        const auto* row = s.current.data() + r * s.stride + 1;
        for (std::size_t c = 0; c < s.width; ++c) alive += row[c];
    }
    s.aliveCount = alive;
    s.generation = e.generation;
    return alive;
}

std::size_t effective_halo_depth(const mpi::RowPartition& part, std::size_t stride,
                                 std::size_t requested, MPI_Comm comm) {
    unsigned long long local = part.rowCount, minimum = 0;
    MPI_Allreduce(&local, &minimum, 1, MPI_UNSIGNED_LONG_LONG, MPI_MIN, comm);
    // Ranks without rows have no neighbours to forward ghosts through.
    if (requested == 0 || minimum == 0) return 0;
    // One ghost message carries depth * stride bytes as an int count.
    const auto limit = static_cast<std::size_t>(INT_MAX) / stride;
    return std::max<std::size_t>(1, std::min({requested, static_cast<std::size_t>(minimum), limit}));
}

} // namespace

std::optional<MpiBenchmarkBatchResult> run_mpi_benchmark_batch(
    GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
    std::uint64_t generations, bool diagnostics, std::size_t haloDepth, MpiBatchProgress* progress) {
    MpiBenchmarkBatchResult result{};
    // Progress needs the compute/halo split, so it implies the timing stamps.
    diagnostics = diagnostics || progress;
    const auto publish = [&](std::uint64_t done) {
        progress->generations.store(done, std::memory_order_relaxed);
        progress->computeUs.store(static_cast<std::uint64_t>(result.computeMs * 1000), std::memory_order_relaxed);
        progress->haloUs.store(static_cast<std::uint64_t>(result.haloMs * 1000), std::memory_order_relaxed);
    };
    const auto stamp = [diagnostics] {
        return diagnostics ? TimingClock::now() : TimingClock::time_point{};
    };
    const auto validationStart = stamp();
    // The caller has built G0. Halo exchange and the untraced sequential
    // kernel allocate nothing and only update cells, population, and generation.
    const bool valid = valid_partition(state, part, comm) && state.generation == 0 &&
        generations > 0 && generations <= std::numeric_limits<std::size_t>::max();
    if (!all_valid(valid, comm)) return std::nullopt;
    const auto depth = effective_halo_depth(part, state.stride, haloDepth, comm);
    result.haloDepth = depth;
    // The ghost block is allocated before the timed region; every rank must
    // agree that it succeeded before any point-to-point exchange.
    GhostBlock block{};
    int allocated = 1;
    try {
        if (depth) block = make_ghost_block(state, part, depth);
    } catch (const std::bad_alloc&) {
        allocated = 0;
    }
    if (!all_valid(allocated, comm)) return std::nullopt;
    if (diagnostics) result.validationMs = milliseconds_since(validationStart);

    MPI_Barrier(comm);
    const auto start = TimingClock::now();
    if (depth == 0) {
        for (std::uint64_t i = 0; i < generations; ++i) {
            const auto haloStart = stamp();
            exchange_halos(state, part, comm, nullptr, nullptr);
            if (diagnostics) result.haloMs += milliseconds_since(haloStart);
            const auto computeStart = stamp();
            step_sequential(state);
            if (diagnostics) result.computeMs += milliseconds_since(computeStart);
            ++result.exchanges;
            if (progress) publish(i + 1);
        }
    } else {
        for (std::uint64_t done = 0; done < generations;) {
            const auto batch = std::min<std::uint64_t>(depth, generations - done);
            const auto haloStart = stamp();
            exchange_ghosts(block, part, comm);
            if (diagnostics) result.haloMs += milliseconds_since(haloStart);
            const auto computeStart = stamp();
            // Errors from the zero frame advance one row per step and need
            // `depth` steps to cross the ghost rows: owned rows stay exact.
            for (std::uint64_t i = 0; i < batch; ++i) step_sequential(block.state);
            if (diagnostics) result.computeMs += milliseconds_since(computeStart);
            done += batch;
            ++result.exchanges;
            if (progress) publish(done);
        }
        commit_owned_rows(block, state);
    }
    const auto populationStart = stamp();
    // This reduction also synchronizes the completion of the last generation.
    result.population = global_population(state, comm);
    const auto finish = TimingClock::now();
    result.elapsedMs = std::chrono::duration<double, std::milli>(finish - start).count();
    if (diagnostics)
        result.populationMs = std::chrono::duration<double, std::milli>(finish - populationStart).count();
    return result;
}

} // namespace conway::core
