#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace conway::core {

// Estado comun a todos los motores. En MPI cada rank tiene el suyo: height son sus
// filas propias, con una fila halo arriba y otra abajo.
struct GameState {
    std::size_t width;
    std::size_t height;     // alto logico (o alto local en MPI)
    std::size_t stride;     // width + 2 (en MPI respeta la misma formula)
    std::vector<std::uint8_t> current;   // stride * (height + 2)
    std::vector<std::uint8_t> next;      // identico tamano
    std::size_t generation{0};
    std::size_t aliveCount{0};
};

// Cada motor lo invoca una vez al final de su paso; no toca los contadores.
inline void swap_buffers(GameState& s) {
    s.current.swap(s.next);
}

}
