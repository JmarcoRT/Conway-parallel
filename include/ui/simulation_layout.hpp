#pragma once

#include "ui/layout.hpp"

#include <string>
#include <ostream>
#include <vector>
#include <cstddef>

namespace conway::ui {

struct SimulationHeaderInfo {
    std::string mode{"Secuencial"};
    std::string filename{"ninguna"};
    std::size_t boardWidth{0};
    std::size_t boardHeight{0};
    std::string statusText{"Pausado"};
};

struct ExecutionInfo {
    std::size_t generation{0};
    std::size_t aliveCount{0};
    std::string stepProgress{"100%"};     // Progreso de cálculo del paso actual
    std::string workersInfo{"—"};
};

struct BoardPanelData {
    std::string title{"CURRENT"};
    std::vector<std::string> lines;
};

struct SimulationLayoutConfig {
    std::size_t width{82};
    std::size_t innerPanelHeight{8};
    bool colorEnabled{true};
    std::size_t terminalHeight{24};
};

// Pantalla de simulacion pura: paneles current, next y ejecucion.
void renderSimulationLayout(
    const SimulationHeaderInfo& header,
    const ExecutionInfo& execution,
    const BoardPanelData& currentPanel,
    const BoardPanelData& nextPanel,
    const SimulationLayoutConfig& config,
    std::ostream& out
);

void renderSimulationLayout(
    const SimulationHeaderInfo& header,
    const ExecutionInfo& execution,
    const BoardPanelData& currentPanel,
    const BoardPanelData& nextPanel,
    const SimulationLayoutConfig& config = SimulationLayoutConfig{}
);

}
