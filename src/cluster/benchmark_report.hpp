#pragma once

#include "benchmark.hpp"
#include "core/engines/mpi.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace conway::cluster {

// cluster.py client watches these lines to warn about a stalled stage.
void client_progress(int rank, std::uint64_t id, const std::string& text);
void root_stage(int rank, std::uint64_t id, const char* name);
void reject(int rank, std::uint64_t id, const char* reason);

// Runs the timed batch, reporting live progress.
std::optional<core::MpiBenchmarkBatchResult> simulate(
        core::GameState& state, const mpi::RowPartition& part, MPI_Comm comm, const BenchmarkRequest& request);
std::optional<core::MpiBenchmarkBatchResult> simulate(
        core::BitState& state, const mpi::RowPartition& part, MPI_Comm comm, const BenchmarkRequest& request);

using RankSplit = std::array<double, 6>;  // rows, compute, halo, total, prepare, collect.

// Collective; rank 0 prints one BENCHRANK line per rank and returns the cells per
// millisecond each sustained (empty when the compute times are not reliable).
std::vector<std::uint64_t> report_ranks(const RankSplit& local, MPI_Comm comm,
        const BenchmarkRequest& request, std::size_t width);

}
