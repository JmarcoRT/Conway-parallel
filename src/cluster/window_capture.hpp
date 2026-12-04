#pragma once

#include "core/game_state.hpp"
#include "mpi/partition.hpp"
#include "mpi/window_trace.hpp"

#include <mpi.h>
#include <cstddef>
#include <cstdint>

namespace conway::cluster {

// Advances one generation capturing the requested window; rank 0 prints the TRACE line.
void capture(core::GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
             const mpi::WindowRequest& request, std::size_t& population, std::uint64_t id);

}
