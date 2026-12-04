#pragma once

#include "core/engines/mpi.hpp"

namespace conway::core::detail {

bool valid_partition(const GameState& state, const mpi::RowPartition& part, MPI_Comm comm);

// Collective: true only when every rank passes a non-zero value.
bool all_valid(int valid, MPI_Comm comm);

void exchange_halos(GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
                    mpi::RankStepTrace* trace, const MpiWindowProbe* window);

std::size_t global_population(const GameState& state, MPI_Comm comm);

}
