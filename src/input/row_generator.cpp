#include "input/row_generator.hpp"

namespace conway::input {
namespace {

std::uint64_t splitmix64(std::uint64_t& state) {
    state += 0x9E3779B97F4A7C15ULL;
    auto z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

}

void generate_row(std::uint32_t seed, std::size_t row, int density, std::span<std::uint8_t> cells) {
    std::uint64_t mix = (static_cast<std::uint64_t>(seed) << 32) ^ static_cast<std::uint64_t>(row);
    auto state = splitmix64(mix);
    for (auto& cell : cells)
        cell = ((splitmix64(state) >> 32) * 10000 >> 32) < static_cast<unsigned>(density);
}

}
