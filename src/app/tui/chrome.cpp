#include "chrome.hpp"

#include <ftxui/screen/string.hpp>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <utility>

namespace conway::app {

using ftxui::Element;

bool colorsEnabled() {
    const char* noColor = std::getenv("NO_COLOR");
    const char* term = std::getenv("TERM");
    return !(noColor && *noColor != '\0') && term && std::string(term) != "dumb";
}

std::string engineName(Engine engine) {
    return engine == Engine::Sequential ? "Secuencial" : engine == Engine::OpenMP ? "OpenMP" : engine==Engine::CUDA ? "CUDA" : "MPI";
}

std::string activePattern(const InteractiveState& state) {
    if (!state.input) {
        return "Sin patrón cargado";
    }
    return state.path + "  ·  " + std::to_string(state.input->height) + " × " +
        std::to_string(state.input->width);
}

// Identidad compartida; no depende de la paleta ANSI del terminal.
ftxui::Color identityCyan() {
    return ftxui::Color::RGB(83, 191, 208);  // #53BFD0
}

Element heading(std::string label) {
    Element output = ftxui::text(std::move(label)) | ftxui::bold;
    return colorsEnabled() ? output | ftxui::color(identityCyan()) : output;
}

// Tres filas de 60 columnas: suficiente presencia sin ocupar un banner grande.
Element renderAppTitle(bool expanded) {
    if (!expanded) return heading("CONWAY PARALLEL") | ftxui::hcenter;
    static constexpr std::array<std::string_view, 3> lettering{
        "███ ███ █  █ █   █ ███ █ █   ███ ███ ███ ███ █   █   ███ █  ",
        "█   █ █ ██ █ █ █ █ █▄█  █    ██▀ █▄█ ██▄ █▄█ █   █   ██  █  ",
        "███ ███ █ ██ ██ ██ █ █  █    █   █ █ █ █ █ █ ███ ███ ███ ███",
    };
    ftxui::Elements lines;
    for (const auto row : lettering) lines.push_back(heading(std::string(row)));
    return ftxui::vbox(std::move(lines)) | ftxui::hcenter;
}

// Identidad compartida, sin datos de configuracion dentro del recuadro.
Element renderAppHeader(std::size_t width, std::size_t height) {
    const bool expandedTitle = width >= 120 && height >= 40;
    ftxui::Elements lines{renderAppTitle(expandedTitle)};
    if (width >= 64 && height > 28) {
        lines.push_back(ftxui::text("Simulación y análisis de programación paralela") |
                        ftxui::hcenter | ftxui::dim);
    }
    return ftxui::vbox(std::move(lines));
}

// Abreviar solo el nombre conserva las dimensiones y la configuracion visibles.
std::string fitContextLabel(const std::string& label, std::size_t columns) {
    if (ftxui::string_width(label) <= static_cast<int>(columns)) return label;
    if (columns == 0) return {};
    std::string result;
    std::size_t used = 0;
    for (const auto& glyph : ftxui::Utf8ToGlyphs(label)) {
        const auto glyphWidth = static_cast<std::size_t>(ftxui::string_width(glyph));
        if (used + glyphWidth >= columns) break;
        result += glyph;
        used += glyphWidth;
    }
    return result + "…";
}

// Una barra secundaria, derivada del estado compartido en cada render.
Element renderContextBar(const InteractiveState& state, std::size_t width) {
    if (state.page == Page::Cluster || state.page == Page::ClusterSetup || state.page == Page::ClusterDidactic)
        return ftxui::text("Clúster · MPI") | ftxui::dim;
    const bool compact = width < 64;
    std::string label = compact ? "" : "Patrón: ";
    std::string dimensions;
    if (state.input) {
        label += std::filesystem::path(state.path).filename().string();
        dimensions = std::to_string(state.input->height) + "×" +
            std::to_string(state.input->width);
        dimensions = compact ? " " + dimensions : " (" + dimensions + ")";
    } else {
        label += "Sin cargar";
    }
    const bool hybrid=state.page==Page::Didactic && state.didactic && state.didactic->isHybrid();
    const std::string engine = hybrid?"MPI + OpenMP":width < 44
        ? (state.engine == Engine::Sequential ? "Sec." : state.engine == Engine::OpenMP ? "OMP" : state.engine==Engine::CUDA ? "CUDA" : "MPI")
        : engineName(state.engine);
    const bool experiment = state.page == Page::ComparisonConfig || state.page == Page::BenchmarkScaling ||
        state.page == Page::ExperimentExecution || state.page == Page::BenchmarkResults || state.page == Page::BenchmarkMenu;
    std::string suffix = dimensions + " · " + (experiment ? "Simulación: " : (compact ? "" : "Motor: ")) + engine;
    if (!hybrid && state.engine == Engine::OpenMP) {
        suffix += width < 44 ? " · H:" : compact ? " · Hilos: " : " · Hilos solicitados: ";
        suffix += std::to_string(state.requestedThreads);
    }
    if (!hybrid && state.engine == Engine::CUDA) suffix += " · B:"+std::to_string(state.cudaBlock.x)+"x"+std::to_string(state.cudaBlock.y);
    if (!hybrid && state.engine == Engine::MPI) suffix += " · P:" + std::to_string(state.mpiProcesses);
    const auto suffixWidth = static_cast<std::size_t>(ftxui::string_width(suffix));
    const auto labelWidth = width > suffixWidth ? width - suffixWidth : 0;
    return ftxui::text(fitContextLabel(label, labelWidth) + suffix) | ftxui::dim;
}

Element panel(std::string title, Element body) {
    return ftxui::vbox({
        heading(std::move(title)),
        ftxui::separator(),
        std::move(body) | ftxui::flex,
    }) | ftxui::border | ftxui::flex;
}

}  // namespace conway::app
