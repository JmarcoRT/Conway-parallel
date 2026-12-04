#pragma once

#include "core/game_state.hpp"
#include "input/input.hpp"
#include "mpi/partition.hpp"

#include <cstdint>
#include <vector>

namespace conway::mpi {

// Estado local de un rank: sus filas ocupan las filas 1..height de `current` y los
// halos quedan a 0. Una particion vacia da height 0. Lanza std::invalid_argument si
// la particion no corresponde a la entrada.
core::GameState make_local_state(const InputData& input,
                                 const RowPartition& part);

// Igual, a partir de las filas propias ya recibidas (row-major, sin halo). Lanza
// std::invalid_argument si el tamano de `rows` no es width * rowCount.
core::GameState make_local_state_from_rows(std::size_t width,
                                           const RowPartition& part,
                                           const std::vector<std::uint8_t>& rows);

// Filas propias, sin halo, en un vector contiguo para reensamblar el tablero.
std::vector<std::uint8_t> pack_local_rows(const core::GameState& s);

}
