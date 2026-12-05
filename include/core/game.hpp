#pragma once

#include "core/game_state.hpp"
#include "core/cuda_launch.hpp"
#include "core/step_trace.hpp"
#include "input/input.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>
#include <memory>

namespace conway {
namespace detail { struct GameTestAccess; }

// Motor de la simulacion. Todos producen el mismo resultado observable.
enum class Engine {
    Sequential,
    OpenMP,
    MPI,         // Owned by SimulationSession; never executed by a local Game.
    CUDA         // Optional local GPU engine; explicit errors, no CPU fallback.
};

// Fachada sobre core::GameState: solo elige el motor local, sin pragmas de OpenMP.
// La seleccion MPI pertenece a la sesion, nunca a un Game que pueda copiarse.
class Game {
public:
    explicit Game(const InputData& input);
    // Copies own independent CPU buffers and start without a GPU cache. Moves
    // transfer exclusive ownership; moved-from objects can be assigned or destroyed.
    ~Game();
    Game(const Game&);
    Game& operator=(const Game&);
    Game(Game&&) noexcept;
    Game& operator=(Game&&) noexcept;

    // Construye el estado de la generacion `start_generation` sin ejecutar los pasos.
    Game(const InputData& input, std::size_t start_generation);

    std::size_t width() const noexcept;
    std::size_t height() const noexcept;
    std::size_t generation() const noexcept;
    std::size_t aliveCount() const noexcept;

    bool isAlive(std::size_t row, std::size_t col) const;

    void setCell(std::size_t row, std::size_t col, bool alive);
    void clear();

    void step();

    // Con sink, el motor entrega la traza al final del paso. CUDA no admite sink.
    void step(core::StepTraceSink* sink);

    // No modifica el tablero ni los contadores: se puede cambiar entre generaciones.
    void setEngine(Engine engine) noexcept;
    Engine engine() const noexcept;

    bool releaseCudaResources() noexcept; // CPU state/configuration remain confirmed.
    core::CudaBlockSize cudaBlockSize() const noexcept;
    // Requires compiled CUDA and a visible device, even before the first step.
    // Failure preserves configuration, cache and confirmed CPU state.
    void setCudaBlockSize(core::CudaBlockSize block);
    core::CudaLaunchGeometry cudaLaunchConfiguration() const;

private:
    // Test-only definition lives in tests/game_test_access.hpp, never in production.
    friend struct detail::GameTestAccess;
    core::CudaBlockSize cudaBlock_{core::kDefaultCudaBlock};
    // Stable layout in CUDA ON/OFF builds. Never shared by copies.
    struct GpuCache;
    std::unique_ptr<GpuCache> gpu_;
    core::GameState state_;
    void swap(Game&) noexcept;
    void stepCuda(core::StepTraceSink*);
    Engine engine_{Engine::Sequential};

    std::size_t index(std::size_t row, std::size_t col) const;
};

}
