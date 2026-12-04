#pragma once

#include <atomic>
#include "core/bit_board.hpp"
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

// Collective on comm; state holds exactly the rows of part, which must match this
// rank. Advances one generation. state.aliveCount stays local; returns the global
// population. A trace must be prepared on every rank with the same request.
// Needs a communicator whose message tags nobody else uses.
std::size_t step_mpi(GameState& state, const mpi::RowPartition& part,
                     MPI_Comm comm, mpi::RankStepTrace* trace = nullptr,
                     MpiWindowProbe* window = nullptr);

// Like step_mpi, with OpenMP over the local rows. Requires MPI_THREAD_FUNNELED
// and a call from the thread that initialized MPI.
std::size_t step_mpi_openmp(GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
                            mpi::RankStepTrace* trace = nullptr);

// Progress read by another thread; written only between halo exchanges.
struct MpiBatchProgress {
    std::atomic<std::uint64_t> generations{0};
    std::atomic<std::uint64_t> computeUs{0}, haloUs{0};
};

struct MpiBenchmarkBatchResult {
    std::size_t population{};
    double elapsedMs{};
    // Wall time of this rank; MPI stages include waiting for peers.
    double validationMs{}, haloMs{}, computeMs{}, populationMs{};
    std::size_t haloDepth{};  // Effective depth: 0 exchanges every generation.
    std::size_t exchanges{};
};

// Runs a whole batch from generation 0, computing 64 cells per operation with
// OpenMP (FUNNELED). Returns empty, collectively, when any
// rank fails a precondition. The timed interval includes the final population.
// haloDepth k >= 1 exchanges k ghost rows every k generations; k is clamped to
// the smallest partition.
std::optional<MpiBenchmarkBatchResult> run_mpi_bit_batch(
    BitState& state, const mpi::RowPartition& part, MPI_Comm comm,
    std::uint64_t generations, bool diagnostics, std::size_t haloDepth = 0,
    MpiBatchProgress* progress = nullptr);

// Same batch on a byte state, packing it before and after the timed interval.
std::optional<MpiBenchmarkBatchResult> run_mpi_benchmark_batch(
    GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
    std::uint64_t generations, bool diagnostics, std::size_t haloDepth = 0,
    MpiBatchProgress* progress = nullptr);

}
