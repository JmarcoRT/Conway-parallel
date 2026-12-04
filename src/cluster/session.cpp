#include "session.hpp"
#include "cluster_didactic.hpp"

#include <algorithm>
#include <array>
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

void announce_members(const Options& o, MPI_Comm comm) {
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

    if (rank == 0) {
        log_builds(names, builds);
        for (int i = 0; i < size; ++i)
            std::cout << "MEMBER\t" << ids[i] << '\t' << i << '\t'
                      << names[i].data() << '\t' << addresses[i].data() << '\n';
        std::cout << "READY" << std::endl;
    } else {
        std::cout << "Grupo listo: nodo " << o.id << ", rank " << rank << ", P=" << size << std::endl;
    }
}

}

void interactive_session(const Options& o, MPI_Comm comm) {
    announce_members(o, comm);
    const auto input_path = std::filesystem::path(o.plan).parent_path() / "entrada.bin";
    run_cluster_didactic(comm, input_path);
}

}
