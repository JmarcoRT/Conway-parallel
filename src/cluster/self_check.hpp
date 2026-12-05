#pragma once

#include "options.hpp"

#include <mpi.h>

namespace conway::cluster {

// Non-interactive run: evolves the pattern on the group and compares every
// generation with the sequential engine on rank 0. Returns the exit code.
int check_conway(const Options& options, MPI_Comm comm);

}
