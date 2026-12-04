#pragma once

#include "options.hpp"

#include <mpi.h>

namespace conway::cluster {

void interactive_session(const Options& options, MPI_Comm comm);

}
