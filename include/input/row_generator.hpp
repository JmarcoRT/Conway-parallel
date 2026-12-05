#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace conway::input {

inline constexpr std::string_view kRowGeneratorVersion = "splitmix64-row-v1";

// Cells of one row of a random board. A row depends only on (seed, row), so every
// node builds its own slice and the board does not change with the row split.
// density is a probability in units of 1/10000.
void generate_row(std::uint32_t seed, std::size_t row, int density, std::span<std::uint8_t> cells);

}
