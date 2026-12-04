// Usage:
//   conway_cluster --server --clients N --plan plan.json [--pattern F --steps S]
//   conway_cluster --client --id I --clients N --port-name P [--pattern F --steps S]
// --interactive serves the application instead of running the self check.

#include "group.hpp"
#include "options.hpp"
#include "self_check.hpp"
#include "session.hpp"
#include "settings.hpp"

#include <mpi.h>
#include <omp.h>

#include <cstdio>
#include <exception>
#include <iostream>
#include <stdexcept>

using namespace conway;

int main(int argc, char** argv) {
    // Only the main thread calls MPI; OpenMP workers just compute.
    int provided = MPI_THREAD_SINGLE;
    MPI_Init_thread(&argc, &argv, MPI_THREAD_FUNNELED, &provided);
    MPI_Comm comm = MPI_COMM_NULL;
    try {
        if (provided < MPI_THREAD_FUNNELED) throw std::runtime_error("MPI sin MPI_THREAD_FUNNELED");
        omp_set_num_threads(cluster::node_threads());
        const cluster::Options o = cluster::parse_options(argc, argv);
        comm = o.server ? cluster::server_comm(o) : cluster::client_comm(o);
        int rc = 0;
        if (o.interactive) cluster::interactive_session(o, comm);
        else rc = cluster::check_conway(o, comm);
        MPI_Comm_free(&comm);
        MPI_Finalize();
        if (o.interactive)
            std::cout << (o.server ? "CLOSED" : "Sesión cerrada") << std::endl;
        return rc;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "conway_cluster: %s\n", e.what());
        if (comm != MPI_COMM_NULL) MPI_Abort(comm, 2);
        MPI_Abort(MPI_COMM_SELF, 2);
        return 2;
    }
}
