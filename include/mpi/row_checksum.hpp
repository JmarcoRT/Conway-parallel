#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace conway::mpi {

// Hash of one global row. The board checksum is the sum over all rows, so ranks
// combine their slices in any split.
inline std::uint64_t row_checksum(std::size_t row, std::span<const std::uint8_t> cells) {
    std::uint64_t hash = 14695981039346656037ULL ^ (static_cast<std::uint64_t>(row) * 0x9E3779B97F4A7C15ULL);
    for (const auto cell : cells) {
        hash ^= cell;
        hash *= 1099511628211ULL;
    }
    return hash;
}

}
