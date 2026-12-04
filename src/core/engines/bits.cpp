#include "core/bit_board.hpp"

#include <algorithm>
#include <bit>
#include <cstring>

// The loader picks the AVX2 version on processors that have it.
#if defined(__GNUC__) && !defined(__clang__) && defined(__x86_64__) && defined(__linux__)
#define CONWAY_VECTOR_CLONES __attribute__((target_clones("avx2", "default")))
#else
#define CONWAY_VECTOR_CLONES
#endif

namespace conway::core {
namespace {

// Adds the eight neighbours of 64 cells at once with bitwise full adders.
CONWAY_VECTOR_CLONES
void next_row(const std::uint64_t* above, const std::uint64_t* row, const std::uint64_t* below,
              std::uint64_t* out, std::ptrdiff_t words) {
#pragma GCC ivdep
    for (std::ptrdiff_t w = 0; w < words; ++w) {
        const auto aw = (above[w] << 1) | (above[w - 1] >> 63), ae = (above[w] >> 1) | (above[w + 1] << 63);
        const auto bw = (row[w] << 1) | (row[w - 1] >> 63), be = (row[w] >> 1) | (row[w + 1] << 63);
        const auto cw = (below[w] << 1) | (below[w - 1] >> 63), ce = (below[w] >> 1) | (below[w + 1] << 63);
        const auto a = above[w], c = below[w];
        const auto a1 = aw ^ a ^ ae, a2 = (aw & a) | (ae & (aw ^ a));
        const auto c1 = cw ^ c ^ ce, c2 = (cw & c) | (ce & (cw ^ c));
        const auto b1 = bw ^ be, b2 = bw & be;
        const auto ones = a1 ^ b1 ^ c1, carry = (a1 & b1) | (c1 & (a1 ^ b1));
        // Two or three neighbours: exactly one of the four weight-two bits is set.
        const auto oneTwo = ((a2 ^ b2) ^ (c2 ^ carry)) & ~((a2 & b2) | (c2 & carry));
        out[w] = oneTwo & (ones | row[w]);
    }
}

std::uint64_t last_word_mask(std::size_t width) {
    return width % 64 ? (std::uint64_t{1} << (width % 64)) - 1 : ~std::uint64_t{0};
}

}

BitState make_bit_state(std::size_t width, std::size_t height) {
    BitState state{};
    state.width = width;
    state.height = height;
    state.stride = bit_row_stride(width);
    state.current.assign(state.stride * (height + 2), 0);
    state.next.assign(state.current.size(), 0);
    return state;
}

void pack_row(std::span<const std::uint8_t> cells, std::uint64_t* words) {
    static_assert(std::endian::native == std::endian::little);
    std::size_t column = 0;
    std::fill_n(words, bit_row_stride(cells.size()) - 2, 0);
    // The multiplication gathers the low bit of eight bytes into the top byte.
    for (; column + 8 <= cells.size(); column += 8) {
        std::uint64_t bytes;
        std::memcpy(&bytes, cells.data() + column, 8);
        words[column / 64] |= ((bytes * 0x0102040810204080ULL) >> 56) << (column % 64);
    }
    for (; column < cells.size(); ++column)
        words[column / 64] |= std::uint64_t{cells[column]} << (column % 64);
}

void unpack_row(const std::uint64_t* words, std::span<std::uint8_t> cells) {
    for (std::size_t column = 0; column < cells.size(); ++column)
        cells[column] = (words[column / 64] >> (column % 64)) & 1;
}

BitState pack_state(const GameState& state) {
    auto bits = make_bit_state(state.width, state.height);
    const auto rows = static_cast<std::ptrdiff_t>(state.height);
#pragma omp parallel for schedule(static)
    for (std::ptrdiff_t r = 1; r <= rows; ++r)
        pack_row({state.current.data() + r * state.stride + 1, state.width}, bits.row(r));
    bits.generation = state.generation;
    bits.aliveCount = state.aliveCount;
    return bits;
}

void unpack_state(const BitState& bits, GameState& state) {
    const auto rows = static_cast<std::ptrdiff_t>(state.height);
#pragma omp parallel for schedule(static)
    for (std::ptrdiff_t r = 1; r <= rows; ++r)
        unpack_row(bits.row(r), {state.current.data() + r * state.stride + 1, state.width});
    state.generation = bits.generation;
    state.aliveCount = bits.aliveCount;
}

void step_bits(BitState& state, bool parallel) {
    const auto rows = static_cast<std::ptrdiff_t>(state.height);
    const auto words = static_cast<std::ptrdiff_t>(state.stride - 2);
    const auto mask = last_word_mask(state.width);
#pragma omp parallel for schedule(static) if(parallel)
    for (std::ptrdiff_t r = 1; r <= rows; ++r) {
        auto* out = state.next.data() + r * state.stride + 1;
        next_row(state.row(r - 1), state.row(r), state.row(r + 1), out, words);
        out[words - 1] &= mask;
    }
    state.current.swap(state.next);
    ++state.generation;
}

std::size_t count_alive(const BitState& state, bool parallel) {
    const auto rows = static_cast<std::ptrdiff_t>(state.height);
    std::size_t alive = 0;
#pragma omp parallel for schedule(static) reduction(+ : alive) if(parallel)
    for (std::ptrdiff_t r = 1; r <= rows; ++r)
        for (std::size_t w = 0; w + 2 < state.stride; ++w) alive += std::popcount(state.row(r)[w]);
    return alive;
}

}
