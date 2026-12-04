#pragma once

#include "core/game_state.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace conway::core {

// One bit per cell, 64 cells per word: bit i of word w is column 64 * w + i.
// A zero word on each side and a zero row above and below form the dead border.
struct BitState {
    std::size_t width{}, height{};
    std::size_t stride{};  // Words per row, border words included.
    std::vector<std::uint64_t> current, next;
    std::size_t generation{}, aliveCount{};

    // First word of a row; rows 1..height are the board, 0 and height + 1 the border.
    std::uint64_t* row(std::size_t r) { return current.data() + r * stride + 1; }
    const std::uint64_t* row(std::size_t r) const { return current.data() + r * stride + 1; }
};

inline std::size_t bit_row_stride(std::size_t width) { return width / 64 + (width % 64 != 0) + 2; }

BitState make_bit_state(std::size_t width, std::size_t height);  // All cells dead.

// cells holds one 0 or 1 byte per column.
void pack_row(std::span<const std::uint8_t> cells, std::uint64_t* words);
void unpack_row(const std::uint64_t* words, std::span<std::uint8_t> cells);

BitState pack_state(const GameState& state);
void unpack_state(const BitState& bits, GameState& state);  // Same dimensions.

// One B3/S23 generation, 64 cells per operation. Leaves aliveCount untouched.
void step_bits(BitState& state, bool parallel = true);
std::size_t count_alive(const BitState& state, bool parallel = true);

}
