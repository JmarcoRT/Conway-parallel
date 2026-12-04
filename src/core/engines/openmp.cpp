#include "core/engines/openmp.hpp"

#include "core/bs23.hpp"
#include "core/game_state.hpp"
#include "core/step_trace.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <omp.h>
#include <vector>

namespace conway::core {

namespace {

thread_local int g_lastOpenMPTeamSize = 1;

}

int last_openmp_team_size() noexcept {
    return g_lastOpenMPTeamSize;
}

void step_openmp(GameState& s, StepTraceSink* sink) {
    const std::uint8_t* const pIn  = s.current.data();
    std::uint8_t* const       pOut = s.next.data();
    const std::size_t stride = s.stride;
    const std::size_t width  = s.width;
    const std::ptrdiff_t height = static_cast<std::ptrdiff_t>(s.height);

    const bool tracing = (sink != kNoTrace);

    std::size_t nextAlive = 0;

    // Cada hilo escribe solo en su posicion, sin sincronizacion.
    std::vector<WorkerRecord> workers;
    if (tracing) {
        workers.resize(static_cast<std::size_t>(omp_get_max_threads()));
    }

    using Clock = std::chrono::steady_clock;
    const std::size_t gen_before = s.generation;
    const auto t_step_begin = tracing ? Clock::now() : Clock::time_point{};

    // Cada hilo recorre filas completas, asi que ninguna celda de `next` se comparte.
#pragma omp parallel reduction(+ : nextAlive)
    {
        const int tid = omp_get_thread_num();
        const int nthreads = omp_get_num_threads();

        const std::size_t kUnset = static_cast<std::size_t>(-1);
        std::size_t first_row_observed = kUnset;
        std::size_t last_row_observed  = 0;
        const auto t_loop_begin = tracing ? Clock::now() : Clock::time_point{};

#pragma omp master
        g_lastOpenMPTeamSize = nthreads;

// La barrera implicita de este for queda DENTRO de loop_duration.
#pragma omp for schedule(static)
        for (std::ptrdiff_t r = 1; r <= height; ++r) {
            const std::size_t row = static_cast<std::size_t>(r);

            if (tracing) {
                if (first_row_observed == kUnset) {
                    first_row_observed = row;
                }
                last_row_observed = row;
            }

            for (std::size_t c = 1; c <= width; ++c) {
                const std::uint8_t cell = next_cell_state(pIn, stride, row, c);
                pOut[row * stride + c] = cell;
                nextAlive += cell;
            }
        }

        if (tracing && first_row_observed != kUnset) {
            // El reloj final se toma tras la barrera: no es solo computo del hilo.
            WorkerRecord& rec = workers[static_cast<std::size_t>(tid)];
            rec.thread_id = tid;
            rec.first_row = first_row_observed;
            rec.end_row   = last_row_observed + 1;  // exclusivo
            rec.cells_processed = (rec.end_row - rec.first_row) * width;
            rec.loop_duration   = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    Clock::now() - t_loop_begin).count());
        }
    }

    s.aliveCount = nextAlive;
    swap_buffers(s);
    ++s.generation;

    if (tracing) {
        const std::uint64_t step_duration = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now() - t_step_begin).count());

        StepTrace trace;
        trace.engine_name      = "openmp";
        trace.requested_threads = 0;  // desconocido para el motor
        trace.effective_threads = g_lastOpenMPTeamSize;
        trace.width             = width;
        trace.height            = static_cast<std::size_t>(height);
        trace.generation_before = gen_before;
        trace.generation_after  = s.generation;
        trace.step_duration     = step_duration;

        // Keep only slots filled by threads that actually visited a row.
        std::erase_if(workers, [](const WorkerRecord& worker) {
            return worker.thread_id < 0;
        });
        trace.workers = std::move(workers);

        sink->onStepComplete(std::move(trace));
    }
}

}
