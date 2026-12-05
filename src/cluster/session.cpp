#include "session.hpp"
#include "capacity.hpp"
#include "cluster_didactic.hpp"
#include "settings.hpp"

#include <omp.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef CONWAY_BUILD_TYPE
#define CONWAY_BUILD_TYPE ""
#endif

namespace conway::cluster {
namespace {

using MemberText = std::array<char, 256>;

MemberText member_text(const std::string& text) {
    MemberText field{};
    const auto count = std::min(text.size(), field.size() - 1);
    for (std::size_t i = 0; i < count; ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        field[i] = c < 32 || c == 127 ? ' ' : text[i];
    }
    return field;
}

void log_builds(const std::vector<MemberText>& names, const std::vector<MemberText>& builds) {
    const int size = static_cast<int>(builds.size());
    for (int i = 0; i < size; ++i) {
        const std::string type = builds[i].data();
        std::clog << "[build] rank=" << i << " host=" << names[i].data()
                  << " type=" << (type.empty() ? "<sin definir>" : type) << std::endl;
        if (type != "Release")
            std::clog << "[build] AVISO: el rank " << i << " (" << names[i].data()
                      << ") no es Release; sus tiempos de benchmark no son comparables."
                      << " Recompila con -DCMAKE_BUILD_TYPE=Release." << std::endl;
    }
}

struct Resources {
    std::vector<int> threads;
    std::vector<std::uint64_t> measured, weights;
};

// Collective: every rank learns every capacity, so all derive the same row layout.
Resources gather_resources(MPI_Comm comm, int rank, int size) {
    int balance = rank == 0 && balance_enabled();
    MPI_Bcast(&balance, 1, MPI_INT, 0, comm);
    const int threads = omp_get_max_threads();
    MPI_Barrier(comm);
    const std::uint64_t measured = measure_capacity();
    Resources all{std::vector<int>(size), std::vector<std::uint64_t>(size), {}};
    MPI_Allgather(&threads, 1, MPI_INT, all.threads.data(), 1, MPI_INT, comm);
    MPI_Allgather(&measured, 1, MPI_UINT64_T, all.measured.data(), 1, MPI_UINT64_T, comm);
    all.weights = balance ? all.measured : std::vector<std::uint64_t>(size, 1);
    return all;
}

void log_resources(const std::vector<MemberText>& names, const Resources& resources) {
    for (std::size_t i = 0; i < names.size(); ++i)
        std::clog << "[capacidad] rank=" << i << " host=" << names[i].data()
                  << " hilos=" << resources.threads[i] << " celdas_por_ms=" << resources.measured[i]
                  << " peso=" << resources.weights[i] << std::endl;
}

// Returns the row weight of every rank.
std::vector<std::uint64_t> announce_members(const Options& o, MPI_Comm comm) {
    int rank = 0, size = 0;
    MPI_Comm_rank(comm, &rank);
    MPI_Comm_size(comm, &size);
    const auto name = member_text(o.hostname);
    const auto address = member_text(o.address);
    const auto build = member_text(CONWAY_BUILD_TYPE);
    std::vector<int> ids(rank == 0 ? size : 0);
    std::vector<MemberText> names(ids.size()), addresses(ids.size()), builds(ids.size());
    MPI_Gather(&o.id, 1, MPI_INT, ids.data(), 1, MPI_INT, 0, comm);
    MPI_Gather(name.data(), name.size(), MPI_CHAR, names.data(), name.size(), MPI_CHAR, 0, comm);
    MPI_Gather(address.data(), address.size(), MPI_CHAR, addresses.data(), address.size(), MPI_CHAR, 0, comm);
    MPI_Gather(build.data(), build.size(), MPI_CHAR, builds.data(), build.size(), MPI_CHAR, 0, comm);

    int valid = size == o.clients + 1;
    if (rank == 0) {
        for (int i = 0; i < size; ++i) valid = valid && ids[i] == i;
    }
    MPI_Bcast(&valid, 1, MPI_INT, 0, comm);
    if (!valid) throw std::runtime_error("la membresia MPI no coincide con el plan");

    const auto resources = gather_resources(comm, rank, size);
    if (rank == 0) {
        log_builds(names, builds);
        log_resources(names, resources);
        for (int i = 0; i < size; ++i)
            std::cout << "MEMBER\t" << ids[i] << '\t' << i << '\t'
                      << names[i].data() << '\t' << addresses[i].data() << '\t'
                      << resources.threads[i] << '\t' << resources.weights[i] << '\n';
        std::cout << "READY" << std::endl;
    } else {
        std::cout << "Grupo listo: nodo " << o.id << ", rank " << rank << ", P=" << size
                  << ", hilos=" << resources.threads[rank] << std::endl;
    }
    return resources.weights;
}

}

void interactive_session(const Options& o, MPI_Comm comm) {
    const auto weights = announce_members(o, comm);
    const auto input_path = std::filesystem::path(o.plan).parent_path() / "entrada.bin";
    run_cluster_didactic(comm, input_path, weights);
}

}
