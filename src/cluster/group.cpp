#include "group.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace conway::cluster {
namespace {

std::string json_string(const std::string& value) {
    std::string escaped;
    for (const unsigned char c : value) {
        if (c == '"' || c == '\\') escaped += '\\';
        if (c < 32) {
            char hex[7];
            std::snprintf(hex, sizeof(hex), "\\u%04x", static_cast<unsigned>(c));
            escaped += hex;
        } else {
            escaped += static_cast<char>(c);
        }
    }
    return escaped;
}

std::vector<std::string> open_ports(int clients) {
    std::vector<std::string> ports(clients);
    for (int i = 0; i < clients; ++i) {
        char port[MPI_MAX_PORT_NAME];
        if (MPI_Open_port(MPI_INFO_NULL, port) != MPI_SUCCESS) {
            throw std::runtime_error("MPI_Open_port fallo");
        }
        ports[i] = port;
    }
    return ports;
}

void publish_plan(const Options& o, const std::vector<std::string>& ports) {
    const auto temporary = o.plan + ".tmp";
    std::ofstream plan(temporary);
    plan << "{\n  \"nodes\": " << o.clients + 1;
    if (o.interactive) plan << ",\n  \"interactive\": 5,\n  \"session_id\": \""
                            << json_string(o.session_id) << "\"";
    plan << ",\n  \"clients\": {\n";
    for (int i = 0; i < o.clients; ++i)
        plan << "    \"" << i + 1 << "\": {\"port_name\": \""
             << json_string(ports[i]) << "\"}" << (i + 1 < o.clients ? "," : "") << '\n';
    plan << "  }\n}\n";
    plan.close();
    if (!plan || std::rename(temporary.c_str(), o.plan.c_str()) != 0) {
        std::remove(temporary.c_str());
        throw std::runtime_error("no se pudo publicar el plan");
    }
    if (o.interactive) std::cout << "PORTS" << std::endl;
}

}

MPI_Comm server_comm(const Options& o) {
    if (o.plan.empty()) throw std::invalid_argument("falta --plan");
    const auto ports = open_ports(o.clients);
    publish_plan(o, ports);

    MPI_Comm comm = MPI_COMM_SELF;
    for (int step = 0; step < o.clients; ++step) {
        MPI_Comm intercomm = MPI_COMM_NULL;
        MPI_Comm_accept(ports[step].c_str(), MPI_INFO_NULL, 0, comm,
                        &intercomm);
        MPI_Comm next = MPI_COMM_NULL;
        MPI_Intercomm_merge(intercomm, 0, &next);
        MPI_Comm_free(&intercomm);
        if (comm != MPI_COMM_SELF) MPI_Comm_free(&comm);
        comm = next;
        MPI_Close_port(ports[step].c_str());
        if (o.interactive) std::cout << "JOIN\t" << step + 1 << std::endl;
    }
    return comm;
}

MPI_Comm client_comm(const Options& o) {
    if (o.id <= 0 || o.port_name.empty()) {
        throw std::invalid_argument("faltan --id o --port-name");
    }
    MPI_Comm intercomm = MPI_COMM_NULL;
    MPI_Comm_connect(o.port_name.c_str(), MPI_INFO_NULL, 0, MPI_COMM_SELF,
                     &intercomm);
    MPI_Comm comm = MPI_COMM_NULL;
    MPI_Intercomm_merge(intercomm, 1, &comm);
    MPI_Comm_free(&intercomm);

    for (int step = o.id; step < o.clients; ++step) {
        MPI_Comm next_inter = MPI_COMM_NULL;
        char dummy[1] = {0};
        MPI_Comm_accept(dummy, MPI_INFO_NULL, 0, comm, &next_inter);
        MPI_Comm next = MPI_COMM_NULL;
        MPI_Intercomm_merge(next_inter, 0, &next);
        MPI_Comm_free(&next_inter);
        MPI_Comm_free(&comm);
        comm = next;
    }
    return comm;
}

}
