#include "core/engines/mpi.hpp"
#include "core/engines/sequential.hpp"
#include "mpi_detail.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <limits>
#include <new>

namespace conway::core {
namespace {

using TimingClock = std::chrono::steady_clock;

double milliseconds_since(TimingClock::time_point start) {
    return std::chrono::duration<double, std::milli>(TimingClock::now() - start).count();
}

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

// All messages are in flight at once: one exchange costs a single network latency.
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

void commit_owned_rows(const GhostBlock& block, GameState& s) {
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

class Batch {
public:
    Batch(GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
          MpiBenchmarkBatchResult& result, bool diagnostics, MpiBatchProgress* progress)
        : state_(state), part_(part), comm_(comm), result_(result),
          // Progress needs the compute/halo split, so it implies the timing stamps.
          diagnostics_(diagnostics || progress), progress_(progress) {}

    bool diagnostics() const { return diagnostics_; }

    TimingClock::time_point stamp() const {
        return diagnostics_ ? TimingClock::now() : TimingClock::time_point{};
    }

    void runPerGeneration(std::uint64_t generations) {
        for (std::uint64_t i = 0; i < generations; ++i) {
            halo([&] { detail::exchange_halos(state_, part_, comm_, nullptr, nullptr); });
            compute([&] { step_sequential(state_); });
            publish(i + 1);
        }
    }

    void runWithGhosts(GhostBlock& block, std::uint64_t generations) {
        for (std::uint64_t done = 0; done < generations;) {
            const auto steps = std::min<std::uint64_t>(result_.haloDepth, generations - done);
            halo([&] { exchange_ghosts(block, part_, comm_); });
            // Errors from the zero frame advance one row per step and need
            // `depth` steps to cross the ghost rows: owned rows stay exact.
            compute([&] { for (std::uint64_t i = 0; i < steps; ++i) step_sequential(block.state); });
            done += steps;
            publish(done);
        }
        commit_owned_rows(block, state_);
    }

private:
    template<class Work>
    void halo(Work work) {
        const auto start = stamp();
        work();
        if (diagnostics_) result_.haloMs += milliseconds_since(start);
        ++result_.exchanges;
    }

    template<class Work>
    void compute(Work work) {
        const auto start = stamp();
        work();
        if (diagnostics_) result_.computeMs += milliseconds_since(start);
    }

    void publish(std::uint64_t done) {
        if (progress_) store(*progress_, done);
    }

    void store(MpiBatchProgress& progress, std::uint64_t done) const {
        progress.generations.store(done, std::memory_order_relaxed);
        progress.computeUs.store(static_cast<std::uint64_t>(result_.computeMs * 1000), std::memory_order_relaxed);
        progress.haloUs.store(static_cast<std::uint64_t>(result_.haloMs * 1000), std::memory_order_relaxed);
    }

    GameState& state_;
    const mpi::RowPartition& part_;
    MPI_Comm comm_;
    MpiBenchmarkBatchResult& result_;
    const bool diagnostics_;
    MpiBatchProgress* progress_;
};

}

std::optional<MpiBenchmarkBatchResult> run_mpi_benchmark_batch(
    GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
    std::uint64_t generations, bool diagnostics, std::size_t haloDepth, MpiBatchProgress* progress) {
    MpiBenchmarkBatchResult result{};
    Batch batch(state, part, comm, result, diagnostics, progress);
    const auto validationStart = batch.stamp();
    const bool valid = detail::valid_partition(state, part, comm) && state.generation == 0 &&
        generations > 0 && generations <= std::numeric_limits<std::size_t>::max();
    if (!detail::all_valid(valid, comm)) return std::nullopt;
    result.haloDepth = effective_halo_depth(part, state.stride, haloDepth, comm);
    // Allocated before the timed region; every rank must agree it succeeded
    // before any point-to-point exchange.
    GhostBlock block{};
    int allocated = 1;
    try {
        if (result.haloDepth) block = make_ghost_block(state, part, result.haloDepth);
    } catch (const std::bad_alloc&) {
        allocated = 0;
    }
    if (!detail::all_valid(allocated, comm)) return std::nullopt;
    if (batch.diagnostics()) result.validationMs = milliseconds_since(validationStart);

    MPI_Barrier(comm);
    const auto start = TimingClock::now();
    if (result.haloDepth == 0) batch.runPerGeneration(generations);
    else batch.runWithGhosts(block, generations);
    const auto populationStart = batch.stamp();
    // This reduction also synchronizes the completion of the last generation.
    result.population = detail::global_population(state, comm);
    const auto finish = TimingClock::now();
    result.elapsedMs = std::chrono::duration<double, std::milli>(finish - start).count();
    if (batch.diagnostics())
        result.populationMs = std::chrono::duration<double, std::milli>(finish - populationStart).count();
    return result;
}

}
