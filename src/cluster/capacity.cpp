#include "capacity.hpp"

#include "core/bit_board.hpp"
#include "mpi/partition.hpp"

#include <algorithm>
#include <chrono>
#include <vector>

namespace conway::cluster {
namespace {

// Larger than the caches, like the boards the cluster computes.
constexpr std::size_t side = 4096;
constexpr std::uint64_t batch = 16;
constexpr auto warmup = std::chrono::milliseconds(200), window = std::chrono::milliseconds(150);
constexpr int windows = 4;

// Cells per millisecond over at least `duration`.
double rate(core::BitState& state, std::chrono::milliseconds duration) {
    std::uint64_t steps = 0;
    const auto start = std::chrono::steady_clock::now();
    std::chrono::duration<double, std::milli> elapsed{};
    do {
        core::step_bits(state, batch);
        steps += batch;
        elapsed = std::chrono::steady_clock::now() - start;
    } while (elapsed < duration);
    return static_cast<double>(side * side * steps) / elapsed.count();
}

}

std::uint64_t measure_capacity() {
    auto state = core::make_bit_state(side, side);
    std::vector<std::uint8_t> cells(side);
    for (std::size_t r = 0; r < side; ++r) {
        for (std::size_t c = 0; c < side; ++c) cells[c] = (c * 7 + r * 13) % 5 == 0;
        core::pack_row(cells, state.row(r + 1));
    }
    // Thread startup and frequency ramp stay outside; the best window ignores
    // interruptions from other programs.
    rate(state, warmup);
    double best = 0;
    for (int i = 0; i < windows; ++i) best = std::max(best, rate(state, window));
    return std::clamp<std::uint64_t>(static_cast<std::uint64_t>(best), 1, mpi::maxRowWeight);
}

}
