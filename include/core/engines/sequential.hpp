#pragma once

#include "core/game_state.hpp"
#include "core/cell_probe.hpp"
#include "core/step_trace.hpp"

namespace conway::core {

// Una generacion en un solo hilo: lee `current`, escribe `next`, fija aliveCount,
// intercambia los buffers e incrementa generation. Es la referencia de correccion.
// Con sink, entrega al final la traza del paso.
void step_sequential(GameState& s, StepTraceSink* sink = kNoTrace, CellProbe* cell = nullptr);

}
