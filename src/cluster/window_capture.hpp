#pragma once

#include "core/game_state.hpp"
#include "mpi/partition.hpp"
#include "mpi/window_trace.hpp"

#include <mpi.h>
#include <cstddef>
#include <cstdint>

namespace conway::cluster {

void capture(core::GameState& state, const mpi::RowPartition& part, const mpi::RowPartition& selected,
             MPI_Comm comm, const mpi::WindowRequest& request, std::size_t& population, std::uint64_t id);

}
