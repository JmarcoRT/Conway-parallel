#pragma once

#include "core/cell_probe.hpp"
#include <cstddef>
#include <cstdint>

namespace conway::core {

// Aplica B3/S23 a la celula logica (row, col), ambas desde 1, leyendo `current`
// con `stride`. No modifica el tablero. Todos los motores comparten esta regla.
std::uint8_t next_cell_state(
    const std::uint8_t* current,
    std::size_t stride,
    std::size_t row,
    std::size_t col);
// Instrumented overload used ONLY for the selected cell; same evaluation.
std::uint8_t next_cell_state(const std::uint8_t* current, std::size_t stride,
                            std::size_t row, std::size_t col, CellEvaluation& capture);

}
