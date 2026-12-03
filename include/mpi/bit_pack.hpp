#pragma once

// Packs binary cells (0/1, one byte each) into 8 cells per byte for network
// transfers. Bit i of byte j holds cell 8*j + i; trailing bits are zero.

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace conway::mpi {

constexpr std::size_t packed_size(std::size_t cells) noexcept { return cells / 8 + (cells % 8 != 0); }

inline std::vector<std::uint8_t> pack_bits(std::span<const std::uint8_t> cells) {
    std::vector<std::uint8_t> packed(packed_size(cells.size()), 0);
    for (std::size_t i = 0; i < cells.size(); ++i)
        packed[i / 8] |= static_cast<std::uint8_t>((cells[i] != 0) << (i % 8));
    return packed;
}

inline void unpack_bits(std::span<const std::uint8_t> packed, std::span<std::uint8_t> cells) {
    if (packed.size() != packed_size(cells.size()))
        throw std::invalid_argument("unpack_bits: tamano empaquetado inconsistente");
    for (std::size_t i = 0; i < cells.size(); ++i)
        cells[i] = static_cast<std::uint8_t>((packed[i / 8] >> (i % 8)) & 1u);
}

} // namespace conway::mpi
