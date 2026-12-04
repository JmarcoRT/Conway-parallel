#include "options.hpp"

#include <cstdlib>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace conway::cluster {
namespace {

bool has_flag(int argc, char** argv, const char* flag) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], flag) == 0) return true;
    }
    return false;
}

std::string get_arg(int argc, char** argv, const char* key) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], key) == 0) return argv[i + 1];
    }
    return {};
}

}

Options parse_options(int argc, char** argv) {
    Options o;
    o.server = has_flag(argc, argv, "--server");
    o.interactive = has_flag(argc, argv, "--interactive");
    o.clients = std::atoi(get_arg(argc, argv, "--clients").c_str());
    o.id = std::atoi(get_arg(argc, argv, "--id").c_str());
    o.plan = get_arg(argc, argv, "--plan");
    o.port_name = get_arg(argc, argv, "--port-name");
    const auto pattern = get_arg(argc, argv, "--pattern");
    if (!pattern.empty()) o.pattern = pattern;
    o.metrics_path = get_arg(argc, argv, "--metrics");
    o.board_path = get_arg(argc, argv, "--board");
    o.hostname = get_arg(argc, argv, "--hostname");
    o.address = get_arg(argc, argv, "--address");
    o.session_id = get_arg(argc, argv, "--session-id");
    const auto steps = get_arg(argc, argv, "--steps");
    if (!steps.empty()) o.steps = std::atoi(steps.c_str());
    if (o.clients <= 0 || o.clients == std::numeric_limits<int>::max() ||
        (!o.server && (o.id < 1 || o.id > o.clients)) || o.steps < 0) {
        throw std::invalid_argument("--clients debe ser > 0 y --steps >= 0");
    }
    return o;
}

}
