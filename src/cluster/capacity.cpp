#include "capacity.hpp"

#include "core/engines/openmp.hpp"
#include "mpi/local_state.hpp"
#include "mpi/partition.hpp"

#include <algorithm>
#include <chrono>
#include <vector>

namespace conway::cluster {
namespace {

constexpr std::size_t side = 1024;
constexpr auto warmup = std::chrono::milliseconds(200), window = std::chrono::milliseconds(150);
constexpr int windows = 4;

// Cells per millisecond over at least `duration`.
double rate(core::GameState& state, std::chrono::milliseconds duration) {
    std::uint64_t steps = 0;
    const auto start = std::chrono::steady_clock::now();
    std::chrono::duration<double, std::milli> elapsed{};
    do {
        core::step_openmp(state);
        ++steps;
        elapsed = std::chrono::steady_clock::now() - start;
    } while (elapsed < duration);
    return static_cast<double>(side * side * steps) / elapsed.count();
}

}

std::uint64_t measure_capacity() {
    std::vector<std::uint8_t> cells(side * side);
    for (std::size_t i = 0; i < cells.size(); ++i) cells[i] = (i * 7 + i / side * 13) % 5 == 0;
    auto state = mpi::make_local_state_from_rows(side, mpi::partition_rows(side, 1, 0), cells);
    // Thread startup and frequency ramp stay outside; the best window ignores
    // interruptions from other programs.
    rate(state, warmup);
    double best = 0;
    for (int i = 0; i < windows; ++i) best = std::max(best, rate(state, window));
    return std::clamp<std::uint64_t>(static_cast<std::uint64_t>(best), 1, mpi::maxRowWeight);
}

}
