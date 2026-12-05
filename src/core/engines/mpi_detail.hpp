#pragma once

#include "core/engines/mpi.hpp"

namespace conway::core::detail {

// Collective: part is this rank's slice of a consistent split.
bool valid_placement(const mpi::RowPartition& part, MPI_Comm comm);

bool valid_partition(const GameState& state, const mpi::RowPartition& part, MPI_Comm comm);

// Collective: true only when every rank passes a non-zero value.
bool all_valid(int valid, MPI_Comm comm);

void exchange_halos(GameState& state, const mpi::RowPartition& part, MPI_Comm comm,
                    mpi::RankStepTrace* trace, const MpiWindowProbe* window);

std::size_t global_population(std::size_t localAlive, MPI_Comm comm);

}
