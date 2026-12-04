#pragma once

#include "core/game_state.hpp"
#include "core/step_trace.hpp"

namespace conway::core {

// Una generacion con OpenMP y la misma semantica que step_sequential. El numero de
// hilos lo fija quien llama. Con sink, cada hilo anota las filas que recorrio.
void step_openmp(GameState& s, StepTraceSink* sink = kNoTrace);

// Número de hilos observado en la región paralela del último step_openmp
// ejecutado por el hilo que consulta esta función.
int last_openmp_team_size() noexcept;

}
