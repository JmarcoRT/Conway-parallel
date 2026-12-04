#pragma once

#include "diagnostics.hpp"
#include "core/game_state.hpp"
#include "input/input.hpp"
#include "mpi/partition.hpp"

#include <mpi.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace conway::cluster {

// Scatters G0 from rank 0 and builds the local state. Collective; returns false,
// leaving state and partition untouched, when any rank cannot allocate.
bool distribute(const InputData& input, MPI_Comm comm, int rank, int size,
                mpi::RowPartition& partition, core::GameState& state, std::size_t* population,
                const BenchmarkDiagnostics* diag = nullptr, std::size_t window = 1);

// Gathers the final board on rank 0. Collective; empty when any rank cannot allocate.
std::optional<std::vector<std::uint8_t>> collect_benchmark_board(
        const core::GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
        const BenchmarkDiagnostics* diag, std::size_t window);

}
