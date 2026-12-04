#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace conway::core {

// Observacion de un trabajador (hilo) durante una generacion. El secuencial tiene
// uno solo; en OpenMP aparecen los hilos que recibieron filas, en orden de thread_id.
// [first_row, end_row) es un rango contiguo de filas logicas, valido con
// schedule(static). loop_duration incluye en OpenMP la espera en la barrera del for:
// no es tiempo de CPU, y las duraciones no deben sumarse ni usarse como cronologia.
struct WorkerRecord {
    int          thread_id       = -1;
    std::size_t  first_row       = 0;
    std::size_t  end_row         = 0;
    std::size_t  cells_processed = 0;
    std::uint64_t loop_duration  = 0;
};

// Traza de una generacion, entregada una sola vez por step en el hilo original.
// requested_threads lo rellena quien la consume (0: desconocido). step_duration no
// tiene el mismo alcance en ambos motores: en OpenMP incluye crear el equipo, las
// barreras y publicar el estado; en el secuencial solo el recorrido. No es el
// cronometro experimental, que mide lotes sin sink.
struct StepTrace {
    std::string  engine_name;
    int          requested_threads = 0;
    int          effective_threads = 0;
    std::size_t  width             = 0;
    std::size_t  height            = 0;
    std::size_t  generation_before = 0;
    std::size_t  generation_after  = 0;
    std::uint64_t step_duration    = 0;
    std::vector<WorkerRecord> workers;
};

// No necesita ser thread-safe.
class StepTraceSink {
public:
    virtual ~StepTraceSink() = default;
    virtual void onStepComplete(StepTrace&& trace) = 0;
};

// Puntero centinela explícito. Pasar este valor (o nullptr) a step_*
// significa "no instrumentar esta llamada".
inline constexpr StepTraceSink* kNoTrace = nullptr;

}
