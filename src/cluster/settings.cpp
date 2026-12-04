#include "settings.hpp"

#include <omp.h>

#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <string_view>

namespace conway::cluster {

std::size_t transfer_window() {
    const auto* value = std::getenv("CONWAY_CLUSTER_BENCH_WINDOW");
    if (!value) return benchmarkWindowBlocks;
    const std::string_view text(value);
    std::size_t window = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), window);
    if (error != std::errc{} || end != text.data() + text.size() || window == 0 || window > maxWindowBlocks)
        throw std::invalid_argument("CONWAY_CLUSTER_BENCH_WINDOW debe estar entre 1 y 32.");
    return window;
}

bool progress_enabled() {
    const auto* value = std::getenv("CONWAY_PROGRESS");
    return !(value && std::string_view(value) == "0");
}

bool balance_enabled() {
    const auto* value = std::getenv("CONWAY_CLUSTER_BALANCE");
    return !(value && std::string_view(value) == "0");
}

std::size_t halo_depth() {
    const auto* value = std::getenv("CONWAY_CLUSTER_HALO_DEPTH");
    if (!value) return defaultHaloDepth;
    const std::string_view text(value);
    std::size_t depth = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), depth);
    if (error != std::errc{} || end != text.data() + text.size() || depth > maxHaloDepth)
        throw std::invalid_argument("CONWAY_CLUSTER_HALO_DEPTH debe estar entre 0 y 1024.");
    return depth;
}

int node_threads() {
    const auto* value = std::getenv("CONWAY_CLUSTER_THREADS");
    if (!value || !*value) return omp_get_max_threads();
    const std::string_view text(value);
    std::size_t threads = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), threads);
    if (error != std::errc{} || end != text.data() + text.size() || threads == 0 || threads > maxNodeThreads)
        throw std::invalid_argument("CONWAY_CLUSTER_THREADS debe estar entre 1 y 1024.");
    return static_cast<int>(threads);
}

}
