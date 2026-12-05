#pragma once

#include "options.hpp"

#include <mpi.h>

namespace conway::cluster {

// Server side: publishes one MPI port per client in the plan file and merges the
// clients in order. Rank 0 of the result is the server.
MPI_Comm server_comm(const Options& options);

// Client side: connects to its port, then helps accept the remaining clients.
MPI_Comm client_comm(const Options& options);

}
