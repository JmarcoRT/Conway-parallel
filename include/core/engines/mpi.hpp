#pragma once

#include <atomic>
#include "core/game_state.hpp"
#include "mpi/partition.hpp"
#include "mpi/step_trace.hpp"
#include <mpi.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace conway::core {
struct MpiWindowProbe {
    std::size_t column{}; // Zero-based global column.
    std::array<std::span<std::uint8_t>, 2> received;
    CellProbe* cell{};
};

// Collective timing aggregation, result defined on rank 0; outside batch interval.
double maximum_rank_milliseconds(double local, MPI_Comm comm);

// Collective on comm, whose rank/size must match part. State contains exactly
// part's rows. All ranks, including empty partitions, call in the same order.
// Global dimensions/generation must agree across ranks; cells are binary and
// column halos zero, as produced by make_local_state_from_rows. Width and the
// global cell count must fit int for the prototype's Scatterv/Gatherv path.
// Exchanges current halos, reuses the sequential traversal and advances once.
// state.aliveCount remains LOCAL; the return value is the GLOBAL population.
// Optional capture must be prepared on EVERY rank with the SAME request before entering this call.
// No capture allocation or transport occurs when trace is null.
// Uses a dedicated communicator (or otherwise exclusively owned message tags).
std::size_t step_mpi(GameState& state, const mpi::RowPartition& part,
                     MPI_Comm comm, mpi::RankStepTrace* trace = nullptr,
                     MpiWindowProbe* window = nullptr);

// Same collective contract as step_mpi. OpenMP computes each local stripe.
// Call from the MPI initializing thread with at least MPI_THREAD_FUNNELED.
std::size_t step_mpi_openmp(GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
                            mpi::RankStepTrace* trace = nullptr);

// Live progress of a distributed batch, read by another thread. Written only at
// halo-exchange boundaries with relaxed atomic stores (never inside the cell
// update): every k generations with ghost zones, every generation with depth 0.
struct MpiBatchProgress {
    std::atomic<std::uint64_t> generations{0};
    std::atomic<std::uint64_t> computeUs{0}, haloUs{0};
};

struct MpiBenchmarkBatchResult {
    std::size_t population{};
    double elapsedMs{};
    // Per-rank monotonic wall time. MPI stages can include waiting for peers.
    double validationMs{}, haloMs{}, computeMs{}, populationMs{};
    std::size_t haloDepth{};  // Effective depth: 0 = original Sendrecv per generation.
    std::size_t exchanges{};  // Halo exchanges performed by this rank.
};

// Distributed Benchmark only. The command and G0 broadcasts must have agreed
// on generations and global dimensions. Each rank provides its initial stripe.
// Rejects collectively before any halo exchange if a local precondition fails.
// Includes final population aggregation in the timed interval.
//
// haloDepth == 0 keeps the original loop: two blocking MPI_Sendrecv and one
// step per generation. haloDepth == k >= 1 uses ghost zones of k rows: one
// non-blocking exchange every k generations plus redundant computation of
// the ghost rows, so network latency is paid once per k generations. k is
// clamped to the smallest partition; ranks without rows force the original loop.
std::optional<MpiBenchmarkBatchResult> run_mpi_benchmark_batch(
    GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
    std::uint64_t generations, bool diagnostics, std::size_t haloDepth = 0,
    MpiBatchProgress* progress = nullptr);

} // namespace conway::core
