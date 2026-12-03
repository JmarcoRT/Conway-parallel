#include "cluster_benchmark_memory.hpp"
#include "app/ftxui_app.hpp"

#include "app/benchmark.hpp"
#include "app/cluster_benchmark.hpp"
#include "app/experiment_csv.hpp"
#include "app/cluster_session.hpp"
#include "app/cluster_didactic_view.hpp"
#include "app/experiment_form_view.hpp"
#include "app/experiment_execution.hpp"
#include "app/comparison_view.hpp"
#include "app/scaling_view.hpp"
#include "ui/responsive_layout.hpp"
#include "ui/allocated_element.hpp"
#include "ui/theme.hpp"
#include <unistd.h>
#include "app/cluster_run_view.hpp"
#include "experiment_input_detail.hpp"
#include "app/controls.hpp"
#include "app/didactic_session.hpp"
#include "app/mpi_didactic_view.hpp"
#include "app/pattern_catalog.hpp"
#include "app/pattern_preview.hpp"
#include "app/simulation.hpp"
#include "app/cuda_info.hpp"
#include "app/cuda_didactic_session.hpp"
#include "ui/cuda_didactic_view.hpp"
#include "ui/board_renderer.hpp"
#include "app/thread_config.hpp"
#include "core/engines/openmp.hpp"
#include "input/input.hpp"
#include "mpi/counts.hpp"

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_base.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>

#include <omp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <streambuf>
#include <thread>
#include <utility>
#include <vector>

namespace conway::app {

namespace {

using namespace std::chrono_literals;
using ftxui::Element;
using ftxui::Event;

// Forward declarations: los helpers de tablero se usan antes de su
// definicion (didacticBoardRows, didacticCurrentRows) y se mantienen
// en el mismo namespace anonimo.
Element cellElement(bool alive, bool colors);
Element cellElement(bool alive, std::size_t cell_chars, bool colors, bool checker = false);
Element didacticCellElement(bool alive, bool revealed,
                             std::int8_t worker_index, bool colors);
Element didacticCellElement(bool alive, bool revealed,
                             std::int8_t worker_index,
                             std::size_t cell_chars, bool colors,
                             bool checker = false);
Element gridElement(std::string value, bool colors);
std::string gridBorder(
    std::size_t columns,
    std::string_view junction,
    std::string_view left,
    std::string_view right);
std::string gridBorder(
    std::size_t columns,
    std::string_view junction,
    std::string_view left,
    std::string_view right,
    std::size_t cell_chars);
std::size_t visibleBoardRows(
    std::size_t screenHeight,
    std::size_t boardHeight,
    bool compact);
std::vector<Element> boardRows(
    const conway::Game& game,
    std::size_t rows,
    std::size_t columns,
    bool colors, std::size_t rowOffset = 0, std::size_t columnOffset = 0, bool showViewport = true);
ftxui::Color workerColor(int index);
class DifferentialOutputBuffer;

// Geometria adaptable para los tableros de la visualizacion didactica.
// Mantiene el tablero cuadrado (en coordenadas logicas) y elige el
// tamano de celda mas grande que permita mostrarlo completo dentro
// del area disponible. Si no cabe, usa cell_chars = 2 (el menor) y un
// viewport con el mayor numero posible de filas y columnas.
using DidacticBoardGeometry = ui::BoardGeometry;

DidacticBoardGeometry computeDidacticBoardGeometry(
    std::size_t panel_inner_width,
    std::size_t panel_inner_height,
    std::size_t board_width,
    std::size_t board_height,
    bool halfBlocks = false);

Element renderDidacticBoardPanel(
    const conway::app::DidacticFrame& frame,
    const DidacticBoardGeometry& geom,
    bool is_next,
    bool colors, bool showViewport = true);

enum class Page {
    Main,
    Cluster,
    ClusterSetup,
    ClusterDidactic,
    Simulation,
    CudaBlocks,
    CudaDidactic,
    Patterns,
    Engines,
    Threads,
    PathInput,
    ThreadInput,
    MPIInput,
    HybridInput,
    ExperimentExecution,
    ComparisonConfig,
    BenchmarkMenu,
    BenchmarkScaling,
    BenchmarkResults,
    Benchmark,
    Didactic
};

enum class MainItem { Didactic, Cluster, Benchmark, Catalog, Engine, Resources, Exit };

struct InteractiveState {
    std::optional<InputData> input;
    std::string path;
    std::string message;
    Engine engine{Engine::Sequential};
    core::CudaBlockSize cudaBlock{core::kDefaultCudaBlock};
    CudaUiInfo cudaInfo;
    int blockSelection{1};
    int requestedThreads{defaultOpenMPThreadCount()};
    int effectiveThreads{0};
    int mpiProcesses{1};
    std::string mpiDraft;
    Page page{Page::Main};
    Page returnAfterCatalog{Page::Main};
    int mainSelection{0};
    int benchmarkSelection{0};
    int patternSelection{0};
    int patternActionSelection{0};
    int engineSelection{0};
    int threadSelection{0};
    bool patternActionsFocused{false};
    std::string pathDraft;
    std::string threadDraft;
    std::unique_ptr<DidacticController> didactic;
    std::optional<BenchmarkResult> benchmark;
    bool benchmarkRunning{false};
};

bool colorsEnabled() {
    const char* noColor = std::getenv("NO_COLOR");
    const char* term = std::getenv("TERM");
    return !(noColor && *noColor != '\0') && term && std::string(term) != "dumb";
}

// FTXUI v5 writes a full raster per draw; keep its event loop but emit only
// rows whose rendered pixels changed.
class DifferentialOutputBuffer final : public std::streambuf {
public:
    explicit DifferentialOutputBuffer(std::streambuf* destination)
        : destination_(destination) {}

    void setFrame(std::string frame, int width, int height) {
        frameRows_.clear();
        std::size_t start = 0;
        while (true) {
            const std::size_t end = frame.find("\r\n", start);
            frameRows_.push_back(frame.substr(start, end - start));
            if (end == std::string::npos) {
                break;
            }
            start = end + 2;
        }
        width_ = width;
        height_ = height;
        framePending_ = true;
    }

protected:
    int_type overflow(int_type character) override {
        if (traits_type::eq_int_type(character, traits_type::eof())) {
            return traits_type::not_eof(character);
        }
        pending_.push_back(traits_type::to_char_type(character));
        return character;
    }

    std::streamsize xsputn(const char* data, std::streamsize size) override {
        pending_.append(data, static_cast<std::size_t>(size));
        return size;
    }

    int sync() override {
        bool written = true;
        if (framePending_) {
            written = drawFrame();
            if (written) {
                framePending_ = false;
                pending_.clear();
            }
        } else if (!pending_.empty()) {
            const auto size = static_cast<std::streamsize>(pending_.size());
            written = destination_->sputn(pending_.data(), size) == size;
            if (written) {
                pending_.clear();
            }
        }
        const int flushStatus = destination_->pubsync();
        return written && flushStatus == 0 ? 0 : -1;
    }

private:
    bool drawFrame() {
        const bool resized = width_ != previousWidth_ || height_ != previousHeight_;
        std::string output;
        if (resized && !previousRows_.empty()) {
            output += "\x1b[2J";
        }
        for (std::size_t row = 0; row < frameRows_.size(); ++row) {
            if (!resized && row < previousRows_.size() &&
                frameRows_[row] == previousRows_[row]) {
                continue;
            }
            output += "\x1b[" + std::to_string(row + 1) + ";1H";
            output += frameRows_[row];
            // Rows span the terminal width; EL here can erase the last cell.
            output += "\x1b[0m";
        }
        if (previousRows_.empty()) {
            output += "\x1b[?25l";
        }
        const auto size = static_cast<std::streamsize>(output.size());
        if (destination_->sputn(output.data(), size) != size) {
            return false;
        }
        previousRows_ = frameRows_;
        previousWidth_ = width_;
        previousHeight_ = height_;
        return true;
    }

    std::streambuf* destination_;
    std::string pending_;
    std::vector<std::string> frameRows_;
    std::vector<std::string> previousRows_;
    int width_{0};
    int height_{0};
    int previousWidth_{0};
    int previousHeight_{0};
    bool framePending_{false};
};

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

ftxui::Color checkerTint(const ftxui::Color& base, bool checker, bool dark) {
    if (!checker) return base;
    // Gamma-corrected interpolation needs different amounts for dark and
    // bright fills to keep the checkerboard difference subtle but visible.
    return dark
        ? ftxui::Color::Interpolate(0.008F, base, ftxui::Color::RGB(255, 255, 255))
        : ftxui::Color::Interpolate(0.08F, base, ftxui::Color::RGB(0, 0, 0));
}

// Two logical rows in one terminal line. The upper half uses the foreground
// colour and the lower half the background colour.
Element halfBlockCell(const ftxui::Color& top, const ftxui::Color& bottom) {
    return ftxui::text("▀") | ftxui::color(top) | ftxui::bgcolor(bottom);
}

Element cellElement(bool alive, bool colors) {
    if (!colors) {
        return ftxui::text(alive ? "▓▓" : "░░");
    }
    const auto background = alive
        ? ftxui::Color::RGB(98, 232, 137)
        : ftxui::Color::RGB(38, 49, 56);
    return ftxui::text("  ") | ftxui::bgcolor(background);
}

// Variante con ancho de celda variable. En modo color se usa
// `cell_chars` espacios como fondo; en modo monocromo se conservan
// los bloques de 2 chars para no romper la estetica de la
// visualizacion normal. El modo compacto permite una sola columna
// por celda y alterna dos tonos muy cercanos para que las celdas
// pegadas sigan siendo distinguibles.
Element cellElement(bool alive, std::size_t cell_chars, bool colors, bool checker) {
    cell_chars = std::clamp<std::size_t>(cell_chars, 1, 8);
    if (!colors) {
        if (cell_chars == 1) return ftxui::text(alive ? "█" : " ");
        return ftxui::text(alive ? "▓▓" : "░░");
    }
    const auto background = checkerTint(alive
        ? ftxui::Color::RGB(98, 232, 137)
        : ftxui::Color::RGB(38, 49, 56), checker, !alive);
    return ftxui::text(std::string(cell_chars, ' ')) | ftxui::bgcolor(background);
}

// Color de un worker para la visualizacion didactica. Mantiene el
// verde #62E889 para celulas vivas (no se usa aqui) y elige una
// paleta distinguible para el resto: cada worker tiene un color
// propio que se aplica a sus celdas reveladas (muertas) y a su
// marca en la lista inferior.
ftxui::Color workerColor(int index) {
    static const ftxui::Color palette[] = {
        ftxui::Color::RGB(0xE8, 0x9E, 0x5A),  // T0 naranja
        ftxui::Color::RGB(0x5A, 0x8F, 0xE8),  // T1 azul
        ftxui::Color::RGB(0xB4, 0x5A, 0xE8),  // T2 morado
        ftxui::Color::RGB(0xE8, 0xD8, 0x5A),  // T3 amarillo
        ftxui::Color::RGB(0x5A, 0xE8, 0xC8),  // T4 verde-azulado
        ftxui::Color::RGB(0xE8, 0x5A, 0x9E),  // T5 rosa
        ftxui::Color::RGB(0xE8, 0x5A, 0x5A),  // T6 rojo
        ftxui::Color::RGB(0x8A, 0x6A, 0xE8),  // T7 indigo
    };
    if (index < 0) return ftxui::Color::RGB(0x1F, 0x2A, 0x30);
    return palette[index % 8];
}

ftxui::Color didacticCellColor(bool alive, bool revealed,
                               std::int8_t worker_index, bool checker) {
    if(!revealed)return checkerTint(workerColor(-1),checker,true);
    const auto background=alive
        ? ftxui::Color::RGB(98,232,137)
        : workerColor(worker_index);
    return checkerTint(background,checker,!alive && worker_index<0);
}

// Celda didactica. alive siempre se pinta verde (#62E889). Las celdas
// muertas usan el color del worker que las revelo (o dim gris si
// no han sido reveladas). Asi el reparto se ve en las celdas
// muertas; las celdas vivas se distinguen por su color canonico.
Element didacticCellElement(bool alive, bool revealed,
                             std::int8_t worker_index, bool colors) {
    return didacticCellElement(alive,revealed,worker_index,2,colors);
}

// Shared by OpenMP and MPI: blank interiors, state conveyed by fill/attributes.
Element didacticCellElement(bool alive, bool revealed,
                             std::int8_t worker_index,
                             std::size_t cell_chars, bool colors, bool checker) {
    cell_chars=std::clamp<std::size_t>(cell_chars,1,8);
    auto cell=ftxui::text(std::string(cell_chars,' '));
    if(!revealed) {
        if(colors)cell=cell|ftxui::bgcolor(didacticCellColor(false,false,worker_index,checker));
        return cell|ftxui::underlined|ftxui::dim;
    }
    if(!colors)return alive?cell|ftxui::inverted:cell;
    return cell|ftxui::bgcolor(didacticCellColor(alive,true,worker_index,checker));
}

// Construye el tablero NEXT del panel didactico, usando la mascara
// de revelado del frame. Las celdas no reveladas se pintan dim;
// las reveladas usan el color del worker.
std::vector<Element> didacticBoardRows(
    const DidacticFrame& frame,
    std::size_t visibleRows,
    std::size_t visibleColumns,
    bool colors
) {
    std::vector<Element> output;
    if (!frame.has_data || frame.width == 0 || frame.height == 0) {
        return output;
    }
    if (visibleRows == 0 || visibleColumns == 0) {
        return output;
    }
    const std::size_t rows = std::min(visibleRows, frame.height);
    const std::size_t columns = std::min(visibleColumns, frame.width);
    output.reserve(rows * 2 + 3);
    output.push_back(gridElement(
        gridBorder(columns, "┬", "┌", "┐"), colors));
    for (std::size_t row = 0; row < rows; ++row) {
        std::vector<Element> cells;
        cells.reserve(columns * 2 + 1);
        cells.push_back(gridElement("│", colors));
        for (std::size_t column = 0; column < columns; ++column) {
            const std::size_t idx = row * frame.width + column;
            const bool alive = frame.next_alive_map[idx] != 0;
            const bool revealed = frame.revealed[idx] != 0;
            const std::int8_t wid =
                revealed ? frame.worker_id[idx] : std::int8_t{-1};
            cells.push_back(didacticCellElement(alive, revealed, wid, colors));
            cells.push_back(gridElement("│", colors));
        }
        output.push_back(ftxui::hbox(std::move(cells)));
        if (row + 1 < rows) {
            output.push_back(gridElement(
                gridBorder(columns, "┼", "├", "┤"), colors));
        } else {
            output.push_back(gridElement(
                gridBorder(columns, "┴", "└", "┘"), colors));
        }
    }
    if (rows < frame.height || columns < frame.width) {
        output.push_back(ftxui::text(
            "Viewport: " + std::to_string(rows) + "/" +
            std::to_string(frame.height) + " filas, " +
            std::to_string(columns) + "/" + std::to_string(frame.width) +
            " columnas") | ftxui::dim);
    }
    return output;
}

// CURRENT del panel didactico. Mismas dimensiones que la salida de
// didacticBoardRows, pero sin mascara: todo esta siempre visible.
std::vector<Element> didacticCurrentRows(
    const DidacticFrame& frame,
    std::size_t visibleRows,
    std::size_t visibleColumns,
    bool colors
) {
    std::vector<Element> output;
    if (!frame.has_data || frame.width == 0 || frame.height == 0) {
        return output;
    }
    if (visibleRows == 0 || visibleColumns == 0) {
        return output;
    }
    const std::size_t rows = std::min(visibleRows, frame.height);
    const std::size_t columns = std::min(visibleColumns, frame.width);
    output.reserve(rows * 2 + 3);
    output.push_back(gridElement(
        gridBorder(columns, "┬", "┌", "┐"), colors));
    for (std::size_t row = 0; row < rows; ++row) {
        std::vector<Element> cells;
        cells.reserve(columns * 2 + 1);
        cells.push_back(gridElement("│", colors));
        for (std::size_t column = 0; column < columns; ++column) {
            const std::size_t idx = row * frame.width + column;
            const bool alive = frame.current_alive_map[idx] != 0;
            cells.push_back(didacticCellElement(alive,true,-1,colors));
            cells.push_back(gridElement("│", colors));
        }
        output.push_back(ftxui::hbox(std::move(cells)));
        if (row + 1 < rows) {
            output.push_back(gridElement(
                gridBorder(columns, "┼", "├", "┤"), colors));
        } else {
            output.push_back(gridElement(
                gridBorder(columns, "┴", "└", "┘"), colors));
        }
    }
    return output;
}

Element gridElement(std::string value, bool colors) {
    Element output = ftxui::text(std::move(value));
    return colors
        ? output | ftxui::color(ftxui::Color::RGB(88, 103, 111))
        : output;
}

std::string gridBorder(
    std::size_t columns,
    std::string_view junction,
    std::string_view left,
    std::string_view right
) {
    std::string output(left);
    for (std::size_t column = 0; column < columns; ++column) {
        output += "──";
        if (column + 1 < columns) {
            output += junction;
        }
    }
    output += right;
    return output;
}

// Variante con ancho de celda variable: cada celda del borde se
// rellena con `cell_chars` copias del caracter "─" (U+2580 top half
// block no sirve: usamos la barra horizontal UTF-8 E2 94 80).
std::string gridBorder(
    std::size_t columns,
    std::string_view junction,
    std::string_view left,
    std::string_view right,
    std::size_t cell_chars
) {
    if (cell_chars < 2) cell_chars = 2;
    if (cell_chars > 8) cell_chars = 8;
    static const std::string kDash = "\xE2\x94\x80";  // "─" UTF-8
    std::string dash;
    dash.reserve(cell_chars * kDash.size());
    for (std::size_t i = 0; i < cell_chars; ++i) {
        dash += kDash;
    }
    std::string output(left);
    for (std::size_t column = 0; column < columns; ++column) {
        output += dash;
        if (column + 1 < columns) {
            output += junction;
        }
    }
    output += right;
    return output;
}

// Calculo de la geometria adaptable. Si el tablero completo cabe en
// el area disponible con cell_chars >= 2, se elige el cell_chars
// mas grande posible. Si no cabe, se usa cell_chars = 2 (el menor)
// y un viewport con el mayor numero de filas/columnas que quepan.
DidacticBoardGeometry computeDidacticBoardGeometry(
    std::size_t panel_inner_width,
    std::size_t panel_inner_height,
    std::size_t board_width,
    std::size_t board_height,
    bool halfBlocks
) {
    // Same adaptive presentation as the catalogue: adjacent cells with a
    // checkerboard tint, and half-block rows when a wide/tall board would
    // otherwise dominate the didactic panel. Worker logic is untouched.
    // Reserve the outer border before choosing a viewport. The compact fitter
    // may omit its own border to fit all cells; this panel always draws one.
    if(panel_inner_width<3 || panel_inner_height<3)return {};
    auto geometry=ui::computeBoardGeometry(
        panel_inner_width-2,panel_inner_height-2,board_width,board_height,2,true,halfBlocks);
    if(geometry.visible_rows && geometry.visible_cols) {
        geometry.compact_border=true;
        geometry.compact_border_light=true;
        geometry.board_chars=geometry.visible_cols*(geometry.half_block?1:geometry.cell_chars)+2;
        geometry.board_lines=(geometry.half_block?(geometry.visible_rows+1)/2:geometry.visible_rows)+2;
    }
    return geometry;
}

// Renderiza un panel (CURRENT o NEXT) aplicando la geometria. La
// cuadrícula se centra horizontal y verticalmente dentro del area
// disponible usando ftxui::filler. Si la geometria indica viewport
// parcial, se anade la nota "Viewport: r/h filas, c/w columnas".
Element renderDidacticBoardPanel(
    const conway::app::DidacticFrame& frame,
    const DidacticBoardGeometry& geom,
    bool is_next,
    bool colors, bool showViewport
) {
    auto cellColor=[&](std::size_t r,std::size_t c) {
        const bool checker=geom.compact && ((r+c)&1U)!=0U;
        if(r>=frame.height || c>=frame.width)
            return didacticCellColor(false,true,std::int8_t{-1},checker);
        const auto index=r*frame.width+c;
        const bool alive=is_next?frame.next_alive_map[index]!=0:frame.current_alive_map[index]!=0;
        if(is_next) {
            const bool revealed=frame.revealed[index]!=0;
            return didacticCellColor(alive,revealed,revealed?frame.worker_id[index]:std::int8_t{-1},checker);
        }
        return didacticCellColor(alive,true,std::int8_t{-1},checker);
    };
    ui::BoardPrimitives primitives{
        [&](std::size_t r,std::size_t c,std::size_t cell) {
            const bool checker=geom.compact && ((r+c)&1U)!=0U;
            if(r>=frame.height || c>=frame.width)return didacticCellElement(false,true,-1,cell,colors,checker);
            const auto index=r*frame.width+c;
            const bool alive=is_next?frame.next_alive_map[index]!=0:frame.current_alive_map[index]!=0;
            if(is_next) {
                const bool revealed=frame.revealed[index]!=0;
                return didacticCellElement(alive,revealed,revealed?frame.worker_id[index]:std::int8_t{-1},cell,colors,checker);
            }
            return didacticCellElement(alive,true,-1,cell,colors,checker);
        },[&](std::string value){return gridElement(std::move(value),colors);},
        [&](std::size_t r,std::size_t bottom,std::size_t c,std::size_t) {
            const auto topColor=cellColor(r,c);
            const auto bottomColor=bottom==std::size_t(-1)
                ? didacticCellColor(false,true,std::int8_t{-1},((r+1+c)&1U)!=0U)
                : cellColor(bottom,c);
            return halfBlockCell(topColor,bottomColor);
        }};
    std::string label;
    if(showViewport && !geom.full_board_shown)label="Viewport: filas "+std::to_string(geom.row_offset+1)+"–"+
        std::to_string(geom.row_offset+geom.visible_rows)+"/"+std::to_string(frame.height)+" · col. "+
        std::to_string(geom.col_offset+1)+"–"+std::to_string(geom.col_offset+geom.visible_cols)+"/"+std::to_string(frame.width);
    return ui::renderBoardGrid(geom,frame.width,frame.height,primitives,nullptr,std::move(label));
}

// Ambos cuerpos reservan la misma cabecera y expanden el area del tablero.
Element didacticBoardBody(Element indicator, Element board) {
    return ftxui::vbox({std::move(indicator), ftxui::text(" "),
                        std::move(board) | ftxui::flex});
}

std::vector<Element> boardRows(
    const Game& game,
    std::size_t rows,
    std::size_t columns,
    bool colors, std::size_t rowOffset, std::size_t columnOffset, bool showViewport
) {
    std::vector<Element> output;
    rowOffset = std::min(rowOffset, game.height() - 1);
    columnOffset = std::min(columnOffset, game.width() - 1);
    const std::size_t visibleRows = std::min(rows, game.height() - rowOffset);
    const std::size_t visibleColumns = std::min(columns, game.width() - columnOffset);
    if (visibleRows == 0 || visibleColumns == 0) {
        return output;
    }
    output.reserve(visibleRows * 2 + 3);
    output.push_back(gridElement(
        gridBorder(visibleColumns, "┬", "┌", "┐"), colors));
    for (std::size_t row = 0; row < visibleRows; ++row) {
        std::vector<Element> cells;
        cells.reserve(visibleColumns * 2 + 1);
        cells.push_back(gridElement("│", colors));
        for (std::size_t column = 0; column < visibleColumns; ++column) {
            cells.push_back(cellElement(game.isAlive(row + rowOffset, column + columnOffset), colors));
            cells.push_back(gridElement("│", colors));
        }
        output.push_back(ftxui::hbox(std::move(cells)));
        if (row + 1 < visibleRows) {
            output.push_back(gridElement(
                gridBorder(visibleColumns, "┼", "├", "┤"), colors));
        } else {
            output.push_back(gridElement(
                gridBorder(visibleColumns, "┴", "└", "┘"), colors));
        }
    }
    if (showViewport && (visibleRows < game.height() || visibleColumns < game.width())) {
        output.push_back(ftxui::text(
            "Viewport: " + std::to_string(visibleRows) + "/" +
            std::to_string(game.height()) + " filas, " +
            std::to_string(visibleColumns) + "/" + std::to_string(game.width()) +
            " columnas") | ftxui::dim);
    }
    if (showViewport && (rowOffset || columnOffset) && !output.empty()) {
        output.back() = ftxui::text("Viewport: filas " + std::to_string(rowOffset + 1) + "–" +
            std::to_string(rowOffset + visibleRows) + "/" + std::to_string(game.height()) +
            " · col. " + std::to_string(columnOffset + 1) + "–" +
            std::to_string(columnOffset + visibleColumns) + "/" + std::to_string(game.width())) | ftxui::dim;
    }
    return output;
}

std::size_t visibleBoardRows(
    std::size_t screenHeight,
    std::size_t boardHeight,
    bool compact
) {
    const std::size_t rowBudget = screenHeight > 17 ? screenHeight - 17 : 1;
    const std::size_t boardRowBudget = compact ? rowBudget / 4 : rowBudget / 2;
    return std::max<std::size_t>(
        1, std::min(boardHeight, boardRowBudget));
}

bool compactBoardStyle(const Game&) {
    // Catalogue previews use adjacent cells with a subtle checkerboard tint
    // instead of an interior grid. Other views keep their original layout.
    return true;
}

ui::BoardGeometry gameBoardGeometry(
    const Game& game,
    std::size_t width,
    std::size_t height,
    bool halfBlocks
) {
    return ui::computeBoardGeometry(
        width, height, game.width(), game.height(), 2, compactBoardStyle(game), halfBlocks);
}

Element renderGameBoard(const Game& game, const ui::BoardGeometry& geom, bool colors) {
    auto fill=[&](std::size_t r,std::size_t c) {
        const bool alive=game.isAlive(r,c);
        return checkerTint(alive
            ? ftxui::Color::RGB(98,232,137)
            : ftxui::Color::RGB(38,49,56),
            geom.compact && ((r+c)&1U)!=0U, !alive);
    };
    ui::BoardPrimitives primitives{
        [&](std::size_t r,std::size_t c,std::size_t cell) {
            const bool checker=geom.compact && ((r+c)&1U)!=0U;
            return cellElement(game.isAlive(r,c),cell,colors,checker);
        },
        [&](std::string value){return gridElement(std::move(value),colors);},
        [&](std::size_t r,std::size_t bottom,std::size_t c,std::size_t) {
            const auto topColor=fill(r,c);
            const auto bottomColor=bottom==std::size_t(-1)
                ? ftxui::Color::RGB(38,49,56)
                : fill(bottom,c);
            return halfBlockCell(topColor,bottomColor);
        }};
    return ui::renderBoardGrid(
        geom,game.width(),game.height(),primitives,nullptr,{});
}

Element fitResultRow(Element row,int width) {
    auto probe=ftxui::Screen::Create(ftxui::Dimension::Fixed(std::max(1,width)),ftxui::Dimension::Fit(row));
    ftxui::Render(probe,row);
    // Fit chose the screen height before flexbox knew the available width.
    // Render resolves the wrapped requirement; the screen itself stays short.
    return row|ftxui::size(ftxui::HEIGHT,ftxui::EQUAL,std::max(1,row->requirement().min_y));
}

std::string benchmarkReport(const BenchmarkResult& result) {
    std::ostringstream output;
    output << std::fixed << std::setprecision(3)
           << "Mediana secuencial: " << result.sequentialMedianMs << " ms\n"
           << "Mediana OpenMP:     " << result.openMPMedianMs << " ms\n"
           << "Speedup:             " << result.speedup << "x\n"
           << "Hilos solicitados:   " << result.requestedThreads << "\n"
           << "Hilos efectivos:     ";
    if (result.effectiveThreadCountStable) {
        output << result.minEffectiveThreads;
    } else {
        output << result.minEffectiveThreads << " - " << result.maxEffectiveThreads
               << " (variaron; eficiencia no representativa)";
    }
    output << "\nEficiencia:          ";
    if (result.efficiencyValid) {
        output << result.efficiency * 100.0 << "%";
    } else {
        output << "no disponible";
    }
    output << "\nEquivalencia:        " << (result.equivalent ? "correcta" : "ERROR")
           << "\nGeneraciones:        " << result.generations
           << "\nRepeticiones:        " << result.repetitions;
    if (result.openMPMedianMs > 0.0 && result.speedup > 0.0) {
        if (result.speedup > 1.0) {
            output << "\nOpenMP fue " << result.speedup << "x más rápido.";
        } else if (result.speedup < 1.0) {
            output << "\nSecuencial fue " << (1.0 / result.speedup) << "x más rápido.";
        } else {
            output << "\nAmbos motores tuvieron tiempos medianos similares.";
        }
    }
    return output.str();
}

class InteractiveApp final : public ftxui::ComponentBase {
public:
    InteractiveApp(ftxui::ScreenInteractive& screen, DifferentialOutputBuffer& output,
                   ExperimentExecution::Backend backend = {}, std::unique_ptr<DidacticController> didactic = {})
        : screen_(screen),
          output_(output),
          catalogPreview_([this]{screen_.PostEvent(Event::Custom);}),
          mainMenu_(makeMenu(mainItems_, state_.mainSelection, [this] { selectMain(); })),
          benchmarkMenu_(makeMenu(benchmarkItems_, state_.benchmarkSelection,
                                  [this] { selectBenchmarkOption(); })),
          patternMenu_(makeMenu(patternItems_, state_.patternSelection,
                                 [this] { selectPattern(); },
                                 [this] { updateCatalogPreview(); })),
          patternActionsMenu_(makeMenu(
              patternActionItems_, state_.patternActionSelection,
              [this] { selectPatternAction(); })),
          engineMenu_(makeMenu(engineItems_, state_.engineSelection,
                               [this] { selectEngine(); })),
          threadMenu_(makeMenu(threadItems_, state_.threadSelection,
                               [this] { selectThreadOption(); })),
          blockMenu_(makeMenu(blockItems_, state_.blockSelection,[this]{selectCudaBlock();})),
          pathInput_(makePathInput()),
          threadInput_(makeThreadInput()),
          mpiInput_(makeMPIInput()) {
        omp_set_num_threads(state_.requestedThreads);
        if(didactic) {
            state_.input=didactic->initialInput();state_.path="Captura didáctica";
            state_.didactic=std::move(didactic);
        }
        Add(mainMenu_);
        Add(benchmarkMenu_);
        Add(patternMenu_);
        Add(patternActionsMenu_);
        Add(engineMenu_);
        didacticEngineMenu_=makeMenu(didacticEngineItems_,didacticEngineSelection_,[this]{selectEngine();});
        Add(didacticEngineMenu_);
        Add(threadMenu_);
        Add(blockMenu_);
        Add(pathInput_);
        Add(threadInput_);
        Add(mpiInput_);
        hybridProcessesInput_=ftxui::Input(&hybridProcessesDraft_,"");
        hybridThreadsInput_=ftxui::Input(&hybridThreadsDraft_,"");
        hybridInput_=ftxui::Container::Vertical({hybridProcessesInput_,hybridThreadsInput_});
        Add(hybridInput_);
        Add(passiveView_);
        Add(benchmarkView_);
        Add(didacticView_);
        mainItems_ = {"Visualización didáctica", "Clúster", "Benchmark", "Catálogo de patrones",
                      "Seleccionar motor", "Configurar recursos", "Salir"};
        benchmarkItems_ = {
            "Comparación de motores", "Escalabilidad",
            "Resultados de la sesión",
        };
        engineItems_ = {"Secuencial", "OpenMP", "MPI", "CUDA", "Volver"};
        blockItems_={"8x8 (64 hilos/bloque)","16x16 (256 hilos/bloque, predeterminado)","32x8 (256 hilos/bloque)","Volver"};
        threadItems_ = {
            "1 hilo", "2 hilos", "4 hilos", "8 hilos",
            "Número personalizado", "Volver",
        };
        auto input = [this]() -> const InputData* {
            return state_.input ? &*state_.input : nullptr;
        };
        auto name = [this] { return std::filesystem::path(state_.path).filename().string(); };
        auto threads = [this] { return state_.requestedThreads; };
        auto style = [](Element row) {
            return colorsEnabled() ? row | ftxui::bgcolor(identityCyan()) |
                ftxui::color(ftxui::Color::RGB(25, 32, 38)) : row | ftxui::inverted;
        };
        experiment_ = std::make_unique<ExperimentExecution>([this] {
            screen_.PostEvent(Event::Custom);
        }, std::move(backend));
        auto submit = [this](bool scaling, ExperimentFormConfig config) {
            return launchExperiment(scaling, std::move(config));
        };
        comparisonForm_ = makeExperimentFormView(false, input, name, threads, style, submit);
        scalingForm_ = makeExperimentFormView(true, input, name, threads, style, submit);
        clusterBenchmarkForm_ = makeExperimentFormView(false, input, name, threads, style, submit,
            [this] {
                return clusterBenchmarkMemory();
            }, [this] { openCatalog(Page::ComparisonConfig); });
        Add(clusterBenchmarkForm_);
        Add(comparisonForm_);
        Add(scalingForm_);
        makeClusterForm();
    }

    ~InteractiveApp() override {
        clusterTicker_ = {};  // Joins: the ticker reads clusterLive_.
        if (clusterBenchmark_) {
            cancelClusterBenchmark_ = true;
            clusterSession_->close();
            clusterBenchmark_->shutdown();
        }
        clusterSession_.reset();
        catalogPreview_.close();
        benchmarkCompletionTimer_.request_stop();
        experiment_->shutdown();
        playbackTimer_.request_stop();
        // La salida normal ya confirmó el cierre asíncrono. La destrucción
        // une el worker ocioso y actúa como respaldo en una salida excepcional.
        state_.didactic.reset();
        if (benchmarkWorker_.joinable()) {
            benchmarkWorker_.join();
        }
    }

    Element Render() override {
        const auto size = controls::terminalSize();
        const bool compact = size.columns < 64 || size.rows < 18;
        Element top = ftxui::vbox({
            renderAppHeader(size.columns, size.rows) | ftxui::border,
            renderContextBar(state_, size.columns),
        });
        top->ComputeRequirement();
        // Los layouts existentes descuentan cuatro filas de cabecera total.
        // Compensar aqui su nueva altura mantiene intacto su presupuesto util.
        const auto extraHeaderRows = static_cast<std::size_t>(
            std::max(0, top->requirement().min_y - 4));
        const bool reduced = !ui::roomyTerminal(size.columns, size.rows);
        const auto extraFooterRows = reduced && !state_.message.empty()
            && state_.page != Page::ExperimentExecution && state_.page != Page::BenchmarkResults && state_.page != Page::CudaDidactic ? 1u : 0u;
        const auto helpWidth = static_cast<std::size_t>(ftxui::string_width(footerText()));
        const auto helpRows = reduced && size.columns > 2 ? (helpWidth + size.columns - 3) / (size.columns - 2) : 1;
        const auto overhead = extraHeaderRows + extraFooterRows + (helpRows > 1 ? helpRows - 1 : 0);
        const auto layoutHeight = size.rows > overhead ? size.rows - overhead : 0;
        Element content;
        switch (state_.page) {
            case Page::CudaDidactic:
                content=renderCudaDidactic();break;
            case Page::Simulation:
                content=renderNormal();break;
            case Page::CudaBlocks:
                content=panel("BLOQUE CUDA",ftxui::vbox({ftxui::paragraph("Enter confirma · Esc conserva. No indica simultaneidad ni ocupación."),blockMenu_->Render()|ftxui::flex}));break;
            case Page::Main:
                content = renderMain();
                break;
            case Page::Cluster:
                content = renderCluster();
                break;
            case Page::ClusterSetup:
                content = renderClusterSetup();
                break;
            case Page::ClusterDidactic:
                content = renderClusterDidactic();
                break;
            case Page::Patterns:
                content = renderPatterns(size.columns, layoutHeight, compact);
                break;
            case Page::Engines:
                content = renderEngines();
                break;
            case Page::Threads:
                content = renderThreads();
                break;
            case Page::PathInput:
                content = renderInput("CARGAR PATRÓN", pathInput_,
                                      "Ruta relativa o absoluta al archivo .txt");
                break;
            case Page::MPIInput:
                content = renderInput("PROCESOS MPI", mpiInput_,
                    "P entre 1 y 1024 · Recomendados: " + std::to_string(recommendedMPIProcesses(state_.input ? state_.input->height : 1024)) +
                    " según afinidad/filas; slots del runtime pueden diferir. Sin sobresuscripción.");
                break;
            case Page::HybridInput:
                content=renderHybridInput();break;
            case Page::ThreadInput:
                content = renderInput("HILOS OPENMP", threadInput_,
                                      "Número entero entre 1 y " +
                                          std::to_string(kMaxOpenMPThreads));
                break;
            case Page::BenchmarkMenu:
                content = renderBenchmarkMenu();
                break;
            case Page::ExperimentExecution:
                content = renderExperiment(false);
                break;
            case Page::ComparisonConfig:
                if (clusterBenchmarkMode_ && clusterSession_->snapshot().phase != ClusterPhase::Ready) {
                    const auto group = clusterSession_->snapshot();
                    content = panel("BENCHMARK DEL CLÚSTER",
                        ftxui::paragraph("Grupo MPI no disponible. " + group.message));
                } else content = panel(clusterBenchmarkMode_ ? "BENCHMARK DEL CLÚSTER" : "COMPARACIÓN DE MOTORES",
                    (clusterBenchmarkMode_ ? clusterBenchmarkForm_ : comparisonForm_)->Render());
                break;
            case Page::BenchmarkScaling:
                content = panel("ESCALABILIDAD · OpenMP / MPI", scalingForm_->Render());
                break;
            case Page::BenchmarkResults:
                content = renderExperiment(true);
                break;
            case Page::Benchmark:
                content = renderBenchmark();
                break;
            case Page::Didactic:
                content = renderDidactic(size.columns, layoutHeight, compact);
                break;
        }

        const auto messageWidth = size.columns > helpWidth + 4 ? size.columns - helpWidth - 4 : 0;
        Element bottom = ftxui::hbox({
            ftxui::text(((state_.page == Page::ExperimentExecution || state_.page == Page::BenchmarkResults)
                && (showingComparison() || showingScaling())) ? "" : fitContextLabel(state_.message, messageWidth)) | ftxui::color(state_.message.starts_with("Error")
                ? ftxui::Color::Red : ftxui::Color::Green),
            ftxui::filler(),
            ftxui::text(footerText()) | ftxui::dim,
        });
        if (reduced) {
            ftxui::Elements lines;
            if (extraFooterRows) lines.push_back(ftxui::text(fitContextLabel(state_.message, size.columns - 2)) |
                ftxui::color(state_.message.starts_with("Error") ? ftxui::Color::Red : ftxui::Color::Green));
            lines.push_back(ftxui::paragraph(footerText()) | ftxui::dim);
            bottom = ftxui::vbox(std::move(lines));
        }
        if (!ui::usableTerminal(size.columns, size.rows)) {
            content = ftxui::vbox({ftxui::paragraph("Terminal insuficiente. Mínimo 40 × 18."),
                ftxui::paragraph("Amplía la ventana. El estado se conserva.")});
            if(state_.page==Page::CudaDidactic)content=ftxui::vbox({
                ftxui::paragraph("Exploración conceptual; no representa el orden de ejecución GPU"),std::move(content)});
            bottom = ftxui::text("Esc volver · Q salir");
        }
        Element frame = ftxui::vbox({
            std::move(top),
            std::move(content) | ftxui::flex,
            std::move(bottom) | ftxui::border,
        });
        const int width = static_cast<int>(size.columns);
        const int height = static_cast<int>(size.rows);
        ftxui::Screen raster = ftxui::Screen::Create(
            ftxui::Dimensions{width, height});
        ftxui::Render(raster, frame);
        output_.setFrame(raster.ToString(), width, height);
        return frame;
    }

    ftxui::Component ActiveChild() override {
        return activeComponent();
    }

    bool OnEvent(Event event) override {
        if(state_.page==Page::Main && (event==Event::Tab || event==Event::TabReverse))return mainMenu_->OnEvent(event==Event::Tab?Event::ArrowDown:Event::ArrowUp);
        if (event == Event::Custom) {
            if (state_.page == Page::ClusterDidactic) pollClusterDidactic();
            if (clusterSession_ && state_.page == Page::Cluster) {
                const auto cluster = clusterSession_->snapshot();
                if (cluster.phase != clusterDisplayPhase_) {
                    clusterScroll_ = 0;
                    clusterInputError_.clear();  // A stale hint must not hide the new phase message.
                    clusterDisplayPhase_ = cluster.phase;
                    if (cluster.phase == ClusterPhase::Ready) clusterDidacticButton_->TakeFocus();
                    if (cluster.phase == ClusterPhase::Lobby) clusterStartButton_->TakeFocus();
                }
                if (!clusterDefaultsApplied_ && !cluster.active()) {
                    if (cluster.defaults) clusterDraft_ = *cluster.defaults;
                    clusterDefaultsApplied_ = true;
                }
            }
            const auto execution=experiment().snapshot();
            if (clusterBenchmarkMode_ && state_.page == Page::ExperimentExecution && cancelClusterBenchmark_ &&
                !execution.active()) {
                const auto group = clusterSession_->snapshot().phase;
                if (group == ClusterPhase::Ready || group == ClusterPhase::Closed || group == ClusterPhase::Lobby)
                    returnToCluster();
            }
            if(execution.phase==ExecutionPhase::Error || (execution.phase==ExecutionPhase::Finished &&
               state_.page!=Page::ExperimentExecution && state_.page!=Page::BenchmarkResults)) completionPendingId_=0;
            catalogPreview_.poll();
            if(normalSession_) {
                normalSession_->poll();
                if(!normalSession_->error().empty() && state_.page==Page::Simulation)state_.message=normalSession_->error();
            }
            bool didacticBecameReady=false;
            if(state_.didactic) {
                const bool preparing=state_.didactic->isPreparing();state_.didactic->poll();
                didacticBecameReady=preparing && state_.didactic->isReady();
                if(!state_.didactic->errorMessage().empty()) state_.message=state_.didactic->usesMPI()
                    ? "Error: captura MPI detenida." : state_.didactic->errorMessage();
                if(didacticBecameReady && state_.page==Page::Didactic && state_.didactic->isPlaying()) armDidacticTimer();
            }
            if ((exitRequested_ || exitWhenExperimentFinishes_) && !experiment().snapshot().active() &&
                catalogPreview_.drained() && (!clusterSession_ || !clusterSession_->snapshot().active()) &&
                (!normalSession_ || normalSession_->closed()) && (!state_.didactic || state_.didactic->closed())) {
                screen_.Exit();
                return true;
            }
            const unsigned pending = pendingEvents_.exchange(0, std::memory_order_acq_rel);
            if ((pending & kBenchmarkEvent) != 0) {
                receiveBenchmarkResult();
            }
            if ((pending & kPlaybackEvent) != 0) {
                if (state_.page == Page::ClusterDidactic && clusterPlayback_.playing && !clusterPlayback_.ticket) {
                    advanceClusterStage();
                    armClusterPlayback();
                } else if(state_.page==Page::Simulation && normalSession_ && normalSession_->isRunning()) {
                    normalSession_->advanceIfRunning();
                    if(!normalSession_->error().empty())state_.message=normalSession_->error();
                    if(normalSession_->isRunning())schedulePlaybackTick();
                } else if(state_.page==Page::CudaDidactic && normalSession_ && normalSession_->isRunning()) {
                    const auto now=std::chrono::steady_clock::now();
                    cudaDidactic_.tick(*normalSession_,now-cudaPlaybackTickAt_);
                    cudaPlaybackTickAt_=now;
                    if(!normalSession_->error().empty()) state_.message=normalSession_->error();
                    if(normalSession_->isRunning()) scheduleCudaPlayback();
                } else if(state_.page==Page::Patterns && catalogPreview_.session() && catalogPreview_.session()->isRunning()) {
                    catalogPreview_.session()->advanceIfRunning();schedulePlaybackTick();
                } else if (state_.page == Page::Didactic && state_.didactic &&
                           state_.didactic->isPlaying() && state_.didactic->isReady() && !didacticBecameReady) {
                    const auto now=std::chrono::steady_clock::now();
                    state_.didactic->tick(now-didacticTickAt_);didacticTickAt_=now;
                    if (state_.didactic->isPlaying() && state_.didactic->isReady()) schedulePlaybackTick();
                }
            }
            return true;
        }
        if (state_.page == Page::Cluster) return handleClusterEvent(event);
        if (state_.page == Page::ClusterDidactic) return handleClusterDidactic(event);
        if (clusterBenchmarkMode_ && state_.page == Page::ExperimentExecution && clusterCancelAsking_) {
            if (!experiment().snapshot().active()) clusterCancelAsking_ = false;
            else if (event.is_character()) {
                const auto key = event.character();
                if (key == "s" || key == "S") { clusterCancelAsking_ = false; cancelClusterBenchmark_ = true; }
                else if (key == "n" || key == "N") clusterCancelAsking_ = false;
                return true;
            }
        }
        if (clusterBenchmarkMode_ && state_.page == Page::ExperimentExecution && event.is_character() &&
            (event.character() == "e" || event.character() == "E")) {
            exportClusterBenchmark();
            return true;
        }
        if (clusterBenchmarkMode_ && state_.page == Page::ComparisonConfig &&
            clusterSession_->snapshot().phase != ClusterPhase::Ready && event != Event::Escape) return true;
        if(state_.page==Page::CudaDidactic) {
            if(event==Event::Escape || (event.is_character() && (event.character()=="x"||event.character()=="X"||event.character()=="q"||event.character()=="Q"))) {
                stopCudaPlayback();state_.page=Page::Main;return true;
            }
            if(!normalSession_ || !cudaDidactic_.initialized())return true;
            if(event==Event::ArrowUp || event==Event::ArrowDown || event==Event::ArrowLeft || event==Event::ArrowRight) {
                cudaViewport_.move(event==Event::ArrowDown?1:event==Event::ArrowUp?-1:0,
                    event==Event::ArrowRight?1:event==Event::ArrowLeft?-1:0);cudaFollow_=false;return true;
            }
            if(event==Event::PageDown) {++cudaDetailRow_;return true;}
            if(event==Event::PageUp) {if(cudaDetailRow_)--cudaDetailRow_;return true;}
            if(event==Event::Home) {cudaDetailRow_=0;return true;}
            if(event.is_character()) {
                const auto k=event.character();const auto& game=normalSession_->game();
                bool selection=true;
                if(k=="[")cudaDidactic_.moveBlock(-1,game);
                else if(k=="]")cudaDidactic_.moveBlock(1,game);
                else if(k=="h"||k=="H")cudaDidactic_.moveThread(-1,0,game);
                else if(k=="l"||k=="L")cudaDidactic_.moveThread(1,0,game);
                else if(k=="j"||k=="J")cudaDidactic_.moveThread(0,1,game);
                else if(k=="k"||k=="K")cudaDidactic_.moveThread(0,-1,game);
                else if(k=="n"||k=="N")cudaDidactic_.nextThread(game);
                else {selection=false;
                    if(k=="v"||k=="V") {cudaDetail_=!cudaDetail_;cudaDetailRow_=0;}
                    if(k=="a"||k=="A")cudaCoverage_=!cudaCoverage_;
                    if(k=="m"||k=="M") {stopCudaPlayback();openEngines(Page::CudaDidactic);return true;}
                    if(k=="b"||k=="B") {stopCudaPlayback();openResources(Page::CudaDidactic);return true;}
                    if(k=="g"||k=="G") {stopCudaPlayback();cudaDidactic_.advance(*normalSession_);cudaFollow_=true;state_.message=normalSession_->error();}
                    if(k=="u"||k=="U") {stopCudaPlayback();cudaDidactic_.recover(*normalSession_);state_.message=normalSession_->error();}
                    if(k=="r"||k=="R") {
                        stopCudaPlayback();
                        if(cudaDidactic_.reset(*normalSession_)) {cudaViewport_={};cudaFollow_=true;cudaDetailRow_=0;}
                        state_.message=normalSession_->error();
                    }
                    if(k==" "||k=="p"||k=="P") {
                        normalSession_->toggleRunning();restartCudaPlaybackTimer();
                        state_.message=normalSession_->error();
                    }
                    if(k=="+"||k=="=") {cudaDidactic_.increaseSpeed();restartCudaPlaybackTimer();}
                    if(k=="-") {cudaDidactic_.decreaseSpeed();restartCudaPlaybackTimer();}
                }
                if(selection) {cudaFollow_=true;cudaDetailRow_=0;}
                return true;
            }
            return true;
        }
        if(state_.page==Page::Simulation) {
            if(event==Event::Escape) {normalSession_->pause();playbackTimer_.request_stop();state_.page=Page::Main;return true;}
            if(event==Event::ArrowUp || event==Event::ArrowDown || event==Event::ArrowLeft || event==Event::ArrowRight) {
                normalViewport_.move(event==Event::ArrowDown?1:event==Event::ArrowUp?-1:0,
                                     event==Event::ArrowRight?1:event==Event::ArrowLeft?-1:0);return true;
            }
            if(event.is_character()) {
                const auto k=event.character();
                if(k=="x"||k=="X") {normalSession_->pause();playbackTimer_.request_stop();state_.page=Page::Main;return true;}
                if(k=="d"||k=="D") {startCudaDidactic();return true;}
                if(k=="m"||k=="M") {openEngines(Page::Simulation);return true;}
                if(k=="b"||k=="B") {openResources(Page::Simulation);return true;}
                if(k=="n"||k=="N") {if(!normalSession_->isRunning())normalSession_->step();}
                if(k=="r"||k=="R") {playbackTimer_.request_stop();normalSession_->reset();if(normalSession_->error().empty()){cudaDidactic_={};cudaViewport_={};}}
                if(k=="u"||k=="U")normalSession_->recover();
                if(k==" "||k=="p"||k=="P") {
                    normalSession_->toggleRunning();if(normalSession_->isRunning())schedulePlaybackTick();else playbackTimer_.request_stop();
                }
                if(!normalSession_->error().empty())state_.message=normalSession_->error();
                else state_.message.clear();
                return true;
            }
        }
        if ((state_.page == Page::ExperimentExecution || state_.page == Page::BenchmarkResults)
            && (showingComparisonSamples() || showingComparisonMethod() || showingScalingSamples() || showingScalingMethod()) && event.is_character()
            && (event.character() == "d" || event.character() == "D")) {
            auto& details = showingScalingSamples() ? scalingSampleDetails_ :
                showingScalingMethod() ? scalingMethodDetails_ :
                showingComparisonSamples() ? comparisonSampleDetails_ : comparisonMethodDetails_;
            details = !details;
            resultRow_ = 0;
            return true;
        }
        if ((state_.page == Page::ExperimentExecution || state_.page == Page::BenchmarkResults)
            && (showingComparison() || showingScaling()) && (event == Event::ArrowLeft || event == Event::ArrowRight)) {
            auto& tab = showingScaling() ? scalingTab_ : comparisonTab_;
            tab = (tab + (event == Event::ArrowRight ? 1 : 2)) % 3;
            resultRow_ = 0;
            return true;
        }
        if ((state_.page == Page::ExperimentExecution || state_.page == Page::BenchmarkResults)
            && (event == Event::ArrowDown || event == Event::ArrowUp || event == Event::Home || event == Event::End)) {
            if (event == Event::Home) resultRow_ = 0;
            else if (event == Event::End) resultRow_ = resultRows_ - 1;
            else resultRow_ += event == Event::ArrowDown ? 1 : -1;
            resultRow_ = std::clamp(resultRow_, 0, std::max(0, resultRows_ - 1));
            return true;
        }
        if (state_.page == Page::Didactic && state_.didactic && state_.didactic->usesMPI()) {
            if (handleHybridSelection(event)) return true;
            if(event.is_character()) {
                const auto k=event.character();
                if(k=="d"||k=="D") {
                    if(!state_.didactic->errorMessage().empty())mpiErrorDetails_=!mpiErrorDetails_;
                    else if(mpiDidacticView_==2)mpiDidacticView_=mpiDidacticHelpReturn_;
                    else {mpiDidacticHelpReturn_=mpiDidacticView_;mpiDidacticView_=2;}
                    mpiDidacticRow_=0;return true;
                }
                if(k=="v"||k=="V"||k=="t"||k=="T") {
                    mpiDidacticView_=state_.didactic->isHybrid()?(mpiDidacticView_==0?1:0):(mpiDidacticView_+1)%3;
                    mpiDidacticRow_=0;return true;
                }
                if(k=="["||k=="]") {
                    const auto capture=state_.didactic->capture();
                    const auto count=capture&&capture->mpiTrace?static_cast<int>(capture->mpiTrace->ranks.size()):state_.mpiProcesses;
                    mpiDidacticRank_=(mpiDidacticRank_+count+(k=="]"?1:-1))%count;
                    if(state_.didactic->isHybrid() && capture && capture->mpiTrace) {
                        const auto& p=capture->mpiTrace->ranks[mpiDidacticRank_].partition;
                        if(!p.empty() && (mpiSelectedRow_<p.firstRow || mpiSelectedRow_>=p.endRow()))
                            mpiSelectedRow_=p.firstRow;
                    }
                    mpiDidacticRow_=0;return true;
                }
            }
            if(event==Event::ArrowLeft||event==Event::ArrowRight) {
                mpiDidacticCol_=std::max(0,mpiDidacticCol_+(event==Event::ArrowRight?1:-1));return true;
            }
            if(event==Event::ArrowDown||event==Event::ArrowUp||event==Event::PageDown||event==Event::PageUp||event==Event::Home||event==Event::End) {
                if(event==Event::Home)mpiDidacticRow_=0;
                else if(event==Event::End)mpiDidacticRow_=100000;
                else mpiDidacticRow_=std::max(0,std::min(mpiDidacticRow_,mpiDidacticMaxOffset_)+(event==Event::ArrowDown?1:event==Event::ArrowUp?-1:event==Event::PageDown?5:-5));
                return true;
            }
        }
        if(state_.page==Page::Patterns) {
            if(event==Event::Tab || event==Event::TabReverse) {catalogDetail_=!catalogDetail_;return true;}
            if(event.is_character()) {
                const auto k=event.character();
                if(k=="u"||k=="U") {usePattern();return true;}
                if(k==" "||k=="p"||k=="P") {
                    if(auto* session=catalogPreview_.session()) {
                        session->toggleRunning();if(session->isRunning())schedulePlaybackTick();else playbackTimer_.request_stop();
                    }
                    return true;
                }
                if(k=="r"||k=="R") {playbackTimer_.request_stop();if(auto* session=catalogPreview_.session())session->reset();return true;}
                if((k=="n"||k=="N") && catalogDetail_) {if(auto* session=catalogPreview_.session())if(!session->isRunning())session->step();return true;}
            }
        }
        const auto terminal = controls::terminalSize();
        const bool reduced = !ui::roomyTerminal(terminal.columns, terminal.rows);
        if (event.is_character() && (event.character() == "v" || event.character() == "V")) {
            if (state_.page == Page::Patterns && reduced) {
                if (catalogDetail_) catalogNext_ = !catalogNext_;
                return true;
            }
            if (state_.page == Page::Didactic && reduced) {
                if (!didacticWorkers_) didacticNext_ = !didacticNext_;
                return true;
            }
        }
        if (state_.page == Page::Patterns && event.is_character()
            && (event.character() == "d" || event.character() == "D")) {
            catalogDetail_ = !catalogDetail_; detailRow_ = 0; return true;
        }
        if (state_.page == Page::Didactic && event.is_character()
            && (event.character() == "t" || event.character() == "T")) {
            didacticWorkers_ = !didacticWorkers_; return true;
        }
        if (state_.page == Page::Patterns && catalogDetail_ && event == Event::Return) {
            usePattern(); return true;
        }
        if ((state_.page == Page::Patterns && catalogDetail_) || state_.page == Page::Didactic) {
            if (event == Event::PageDown || event == Event::PageUp) {
                auto& scroll = state_.page == Page::Didactic ? workerRow_ : detailRow_;
                scroll = std::max(0, scroll + (event == Event::PageDown ? 1 : -1)); return true;
            }
            const int dy = event == Event::ArrowDown ? 1 : event == Event::ArrowUp ? -1 : 0;
            const int dx = event == Event::ArrowRight ? 1 : event == Event::ArrowLeft ? -1 : 0;
            if (dy || dx) {
                if (state_.page == Page::Didactic && didacticWorkers_) workerRow_ = std::max(0, workerRow_ + dy);
                else (state_.page == Page::Patterns ? catalogViewport_ : didacticViewport_).move(dy,dx);
                return true;
            }
        }
        if (event == Event::Escape) {
            goBack();
            return true;
        }
        if (state_.page == Page::Patterns &&
            handlePatternNavigationBoundary(event)) {
            return true;
        }
        if (event.is_character()) {
            const std::string key = event.character();
            if (handleShortcut(key)) {
                return true;
            }
        }
        if (state_.page == Page::Didactic && event.is_character()) {
            const std::string key = event.character();
            if (key == "x" || key == "X" || key == "q" || key == "Q") {
                goBack();
                return true;
            }
            if (key == "m" || key == "M") {
                if(state_.didactic) state_.didactic->pause();
                openEngines(Page::Didactic);
                return true;
            }
            if (key == "n" || key == "N") {
                if (state_.didactic) state_.didactic->stepStage();
                return true;
            }
            if (key == " " || key == "p" || key == "P") {
                if (state_.didactic) {
                    state_.didactic->togglePlay();
                    if (state_.didactic->isPlaying() && state_.didactic->isReady()) {
                        armDidacticTimer();
                    } else {
                        playbackTimer_.request_stop();
                    }
                }
                return true;
            }
            if (key == "r" || key == "R") {
                if (state_.didactic) {
                    playbackTimer_.request_stop();
                    if(state_.didactic->isHybrid()) {
                        state_.didactic->pause();
                        resetMPIView();
                    }
                    state_.didactic->resetToInitial();
                }
                return true;
            }
            if (key == "+" || key == "=") {
                if (state_.didactic) state_.didactic->increaseSpeed();
                return true;
            }
            if (key == "-" || key == "_") {
                if (state_.didactic) state_.didactic->decreaseSpeed();
                return true;
            }
        }
        // Enter repetido permanece en la comparación, incluso al finalizar.
        // Esc vuelve al submenú sin iniciar otra medición accidentalmente.
        if (state_.page == Page::Benchmark && event == Event::Return) {
            return true;
        }
        if (event == Event::Return && state_.page == Page::PathInput) {
            loadPathDraft();
            return true;
        }
        if (event == Event::Return && state_.page == Page::ThreadInput) {
            applyThreadDraft();
            return true;
        }
        if(event==Event::Return && state_.page==Page::HybridInput) {
            applyHybridDraft();return true;
        }
        if (event == Event::Return && state_.page == Page::MPIInput) {
            applyMPIDraft(); return true;
        }
        return activeComponent()->OnEvent(event);
    }

private:
    static constexpr unsigned kPlaybackEvent = 1U;
    static constexpr unsigned kBenchmarkEvent = 2U;

    void armDidacticTimer() {didacticTickAt_=std::chrono::steady_clock::now();schedulePlaybackTick();}

    void schedulePlaybackTick(std::chrono::milliseconds delay=150ms) {
        playbackTimer_.request_stop();
        playbackTimer_ = std::jthread([this,delay](std::stop_token stopToken) {
            std::mutex mutex;std::condition_variable_any wake;std::unique_lock lock(mutex);
            wake.wait_for(lock,stopToken,delay,[]{return false;});
            if (!stopToken.stop_requested()) {
                pendingEvents_.fetch_or(kPlaybackEvent, std::memory_order_release);
                screen_.PostEvent(Event::Custom);
            }
        });
    }

    void stopCudaPlayback() {
        if(normalSession_) normalSession_->pause();
        playbackTimer_.request_stop();
        pendingEvents_.fetch_and(~kPlaybackEvent,std::memory_order_acq_rel);
        cudaDidactic_.restartPlaybackClock();
    }
    void scheduleCudaPlayback() {
        const auto delay=std::chrono::milliseconds(static_cast<int>(std::ceil(1000./cudaDidactic_.speed())));
        schedulePlaybackTick(delay);
    }
    void restartCudaPlaybackTimer() {
        playbackTimer_.request_stop();
        pendingEvents_.fetch_and(~kPlaybackEvent,std::memory_order_acq_rel);
        cudaDidactic_.restartPlaybackClock();
        cudaPlaybackTickAt_=std::chrono::steady_clock::now();
        if(normalSession_ && normalSession_->isRunning()) scheduleCudaPlayback();
    }

    static ftxui::Component makeMenu(
        std::vector<std::string>& items,
        int& selection,
        std::function<void()> onEnter,
        std::function<void()> onChange = {}
    ) {
        ftxui::MenuOption option;
        option.focused_entry = &selection;
        option.entries_option.transform = [](const ftxui::EntryState& entry) {
            Element row = ftxui::text((entry.active ? "> " : "  ") + entry.label);
            if (entry.active) row = row | ftxui::bold;
            if (entry.focused) {
                row = colorsEnabled()
                    ? row | ftxui::bgcolor(identityCyan()) |
                        ftxui::color(ftxui::Color::RGB(25, 32, 38))
                    : row | ftxui::inverted;
            }
            return row;
        };
        option.on_enter = std::move(onEnter);
        option.on_change = std::move(onChange);
        return ftxui::Menu(&items, &selection, std::move(option));
    }

    ftxui::Component makePathInput() {
        ftxui::InputOption option;
        option.multiline = false;
        option.placeholder = "patterns/blinker.txt";
        return ftxui::Input(&state_.pathDraft, std::move(option));
    }

    ftxui::Component makeMPIInput() {
        ftxui::InputOption option;
        option.multiline = false;
        option.placeholder = "1-1024";
        return ftxui::Input(&state_.mpiDraft, std::move(option));
    }

    ftxui::Component makeThreadInput() {
        ftxui::InputOption option;
        option.multiline = false;
        option.placeholder = "1-64";
        return ftxui::Input(&state_.threadDraft, std::move(option));
    }

    ftxui::Component activeComponent() const {
        switch (state_.page) {
            case Page::CudaDidactic:
            case Page::Simulation: return passiveView_;
            case Page::CudaBlocks: return blockMenu_;
            case Page::Main: return mainMenu_;
            case Page::Cluster:
                switch (clusterSession_->snapshot().phase) {
                    case ClusterPhase::Ready: return clusterReadyActions_;
                    case ClusterPhase::Lobby: return clusterStartButton_;
                    default: return clusterForm_;
                }
            case Page::ClusterSetup: return clusterSetupForm_;
            case Page::ClusterDidactic: return passiveView_;
            case Page::BenchmarkMenu: return benchmarkMenu_;
            case Page::ExperimentExecution: return benchmarkView_;
            case Page::ComparisonConfig: return clusterBenchmarkMode_ ? clusterBenchmarkForm_ : comparisonForm_;
            case Page::BenchmarkScaling: return scalingForm_;
            case Page::BenchmarkResults: return benchmarkView_;
            case Page::Patterns:
                return state_.patternActionsFocused
                    ? patternActionsMenu_ : patternMenu_;
            case Page::Engines: return isDidacticEngineMenu()?didacticEngineMenu_:engineMenu_;
            case Page::Threads: return state_.engine==Engine::Sequential?passiveView_:threadMenu_;
            case Page::MPIInput: return mpiInput_;
            case Page::HybridInput: return hybridInput_;
            case Page::PathInput: return pathInput_;
            case Page::ThreadInput: return threadInput_;
            case Page::Benchmark: return benchmarkView_;
            case Page::Didactic: return didacticView_;
        }
        return mainMenu_;
    }

    void refreshPatterns() {
        catalogDetail_ = false;
        std::string previousPath;
        if (state_.patternSelection >= 0 &&
            static_cast<std::size_t>(state_.patternSelection) <
                catalog_.entries.size()) {
            previousPath = catalog_.entries[static_cast<std::size_t>(
                state_.patternSelection)].path;
        }
        catalog_ = discoverPatterns("patterns", clusterPatternPreflight());
        patternItems_.clear();
        patternItems_.reserve(std::max<std::size_t>(1, catalog_.entries.size()));
        for (const PatternEntry& entry : catalog_.entries) {
            std::string label = entry.name;
            if (entry.valid()) {
                label += "  ·  " + std::to_string(entry.height) + " × " +
                    std::to_string(entry.width);
                if (!entry.type.empty()) {
                    label += "  ·  " + entry.type;
                }
            } else {
                label += "  ·  inválido: " + entry.error;
            }
            patternItems_.push_back(std::move(label));
        }
        if (patternItems_.empty()) {
            patternItems_.push_back("No hay patrones .txt disponibles");
            state_.patternSelection = 0;
        } else if (!previousPath.empty()) {
            state_.patternSelection = 0;
            for (std::size_t i = 0; i < catalog_.entries.size(); ++i) {
                if (catalog_.entries[i].path == previousPath) {
                    state_.patternSelection = static_cast<int>(i);
                    break;
                }
            }
        } else if (state_.input) {
            for (std::size_t i = 0; i < catalog_.entries.size(); ++i) {
                if (catalog_.entries[i].path == state_.path) {
                    state_.patternSelection = static_cast<int>(i);
                    break;
                }
            }
        }
        patternActionItems_ = {"Usar patrón", "Ruta manual...", "Volver"};
        state_.patternActionSelection = 0;
        state_.patternActionsFocused = false;
        updateCatalogPreview();
    }

    bool handlePatternNavigationBoundary(const Event& event) {
        if (event == Event::ArrowDown && !state_.patternActionsFocused &&
            !patternItems_.empty() &&
            state_.patternSelection ==
                static_cast<int>(patternItems_.size() - 1)) {
            state_.patternActionsFocused = true;
            state_.patternActionSelection = 0;
            return true;
        }
        if (event == Event::ArrowUp && state_.patternActionsFocused &&
            state_.patternActionSelection == 0 && !patternItems_.empty()) {
            state_.patternActionsFocused = false;
            state_.patternSelection =
                static_cast<int>(patternItems_.size() - 1);
            updateCatalogPreview();
            return true;
        }
        if (event == Event::ArrowDown && state_.patternActionsFocused &&
            state_.patternActionSelection ==
                static_cast<int>(patternActionItems_.size() - 1) &&
            !patternItems_.empty()) {
            state_.patternActionsFocused = false;
            state_.patternSelection = 0;
            updateCatalogPreview();
            return true;
        }
        if (event == Event::ArrowUp && !state_.patternActionsFocused &&
            state_.patternSelection == 0 && !patternItems_.empty()) {
            state_.patternActionsFocused = true;
            state_.patternActionSelection =
                static_cast<int>(patternActionItems_.size() - 1);
            return true;
        }
        return false;
    }

    void updateCatalogPreview() {
        catalogViewport_ = {};
        detailRow_ = 0;
        playbackTimer_.request_stop();
        if(!catalog_.error.empty() || catalog_.entries.empty()) {catalogPreview_.select(PatternEntry{.error=catalog_.error.empty()?"No hay patrones disponibles.":catalog_.error});return;}
        catalogPreview_.select(catalog_.entries.at(static_cast<std::size_t>(state_.patternSelection)), clusterPatternPreflight());
    }

    void openCatalog(Page destination=Page::Main) {
        if(experiment().snapshot().active()) {state_.message="Catálogo disponible al finalizar el experimento.";return;}
        state_.returnAfterCatalog=destination;refreshPatterns();state_.page=Page::Patterns;
    }
    void leaveCatalog() {
        playbackTimer_.request_stop();catalogPreview_.close();
    }
    void refreshCuda(core::CudaBlockSize block) {
        auto info=inspectCuda(state_.input?state_.input->width:1,state_.input?state_.input->height:1,block);
        if(!info.available && normalSession_) {info.gpu=state_.cudaInfo.gpu;info.geometry=state_.cudaInfo.geometry;}
        state_.cudaInfo=std::move(info);
    }
    bool isDidacticEngineMenu() const {
        return configReturn_==Page::Didactic || configReturn_==Page::CudaDidactic;
    }
    void openEngines(Page destination=Page::Main) {
        configReturn_=destination;
        if(normalSession_)normalSession_->pause();playbackTimer_.request_stop();
        refreshCuda(state_.cudaBlock);state_.page=Page::Engines;
    }
    bool applyNormalConfiguration(Engine engine,core::CudaBlockSize block) {
        std::optional<CudaUiInfo> candidateInfo;
        if(engine==Engine::CUDA) {
            auto info=inspectCuda(state_.input?state_.input->width:1,state_.input?state_.input->height:1,block);
            if(!info.available) {state_.message="Error: "+info.diagnostic;return false;}
            candidateInfo=std::move(info);
        }
        try {
            if(normalSession_)normalSession_->configure(engine,state_.mpiProcesses,block);
            state_.engine=engine;state_.cudaBlock=block;
            if(candidateInfo)state_.cudaInfo=std::move(*candidateInfo);
            return true;
        } catch(const std::exception& e) {state_.message="Error al configurar: "+std::string(e.what());return false;}
    }
    void selectCudaBlock() {
        if(state_.blockSelection==3) {state_.page=configReturn_;return;}
        const core::CudaBlockSize presets[]={core::kCudaBlock8x8,core::kCudaBlock16x16,core::kCudaBlock32x8};
        if(applyNormalConfiguration(Engine::CUDA,presets[state_.blockSelection])) {
            state_.message="Bloque CUDA confirmado: "+cudaGeometryLabel(state_.cudaBlock,state_.cudaInfo);
            if(configReturn_==Page::CudaDidactic && normalSession_) {
                cudaDidactic_.refresh(normalSession_->game());cudaFollow_=true;cudaDetailRow_=0;
            }
            state_.page=configReturn_;
        }
    }
    void startNormal() {
        if(experiment().snapshot().active()) {state_.message="Espera al experimento antes de simular.";return;}
        if(!state_.input) {openCatalog(Page::Simulation);return;}
        try {
            if(state_.engine==Engine::CUDA && !normalSession_) {refreshCuda(state_.cudaBlock);if(!state_.cudaInfo.available) {state_.message="Error: "+state_.cudaInfo.diagnostic;return;}}
            if(!normalSession_)normalSession_=std::make_unique<SimulationSession>(*state_.input,state_.engine,
                defaultMPIOptions(state_.mpiProcesses),[this]{screen_.PostEvent(Event::Custom);},false,state_.cudaBlock);
            normalSession_->pause();state_.page=Page::Simulation;state_.message=normalSession_->error();
        } catch(const std::exception& e) {state_.message="Error al abrir simulación: "+std::string(e.what());}
    }
    void startCudaDidactic() {
        if(experiment().snapshot().active()) {state_.message="Espera al experimento antes de explorar CUDA.";return;}
        playbackTimer_.request_stop();pendingEvents_.fetch_and(~kPlaybackEvent,std::memory_order_acq_rel);
        if(normalSession_)normalSession_->pause();
        if(!state_.input) {openCatalog(Page::CudaDidactic);return;}
        startNormal();
        if(!normalSession_ || state_.page!=Page::Simulation)return;
        if(normalSession_->busy() || normalSession_->game().engine()!=Engine::CUDA) {
            state_.message="Espera o recupera la configuración CUDA con U antes de explorar.";return;
        }
        cudaDidactic_.enter(*normalSession_);cudaFollow_=true;state_.page=Page::CudaDidactic;
    }
    Element renderCudaDidactic() {
        if(!normalSession_ || !cudaDidactic_.initialized())return ftxui::text("Sin sesión confirmada. Esc menú.");
        return panel("DIDÁCTICA CUDA",ui::allocatedElement([this](int width,int height) {
            ui::CudaDidacticPrimitives primitives{
                [](bool alive,std::size_t width){return didacticCellElement(alive,true,-1,width,colorsEnabled());},
                [](std::string line){return gridElement(std::move(line),colorsEnabled());},colorsEnabled()};
            const auto& error=normalSession_->error().empty() && state_.message.starts_with("Error")?state_.message:normalSession_->error();
            return ui::renderCudaDidactic(normalSession_->game(),cudaDidactic_.frame(),state_.cudaInfo.gpu,error,
                cudaViewport_,cudaDetail_,cudaDetailRow_,cudaFollow_,width,height,primitives,cudaCoverage_,normalSession_->isRunning(),cudaDidactic_.speed());
        }));
    }
    Element renderNormal() {
        if(!normalSession_)return ftxui::text("Sin simulación confirmada. V para abrir.");
        return ui::allocatedElement([this](int width,int height) {
            const auto& game=normalSession_->game();
            const auto rows=static_cast<std::size_t>(std::max(1,(height-7)/2));
            const auto cols=static_cast<std::size_t>(std::max(1,(width-3)/3));
            normalViewport_.clamp(game.height(),game.width(),rows,cols);
            ftxui::Elements lines;
            lines.push_back(heading("SIMULACIÓN NORMAL · "+engineName(normalSession_->engine())));
            lines.push_back(ftxui::text("Generación "+std::to_string(game.generation())+" · Vivas "+std::to_string(game.aliveCount())+
                (normalSession_->busy()?" · Operación pendiente":normalSession_->isRunning()?" · En ejecución":" · En pausa")));
            if(state_.engine==Engine::CUDA) {
                lines.push_back(ftxui::paragraph("GPU: "+state_.cudaInfo.gpu));
                if(width<64) {
                    lines.push_back(ftxui::text("Bloque "+std::to_string(state_.cudaBlock.x)+"x"+std::to_string(state_.cudaBlock.y)+
                        " · "+std::to_string(state_.cudaBlock.x*state_.cudaBlock.y)+" h/bloque"));
                    if(state_.cudaInfo.geometry)lines.push_back(ftxui::text("grid "+std::to_string(state_.cudaInfo.geometry->gridX)+
                        "x"+std::to_string(state_.cudaInfo.geometry->gridY)));
                } else lines.push_back(ftxui::text(cudaGeometryLabel(state_.cudaBlock,state_.cudaInfo)));
            }
            if(!normalSession_->error().empty())lines.push_back(ftxui::paragraph(normalSession_->error())|ftxui::color(ftxui::Color::Red));
            lines.push_back(heading("CURRENT · snapshot confirmado"));
            lines.push_back(ftxui::vbox(boardRows(game,rows,cols,colorsEnabled(),normalViewport_.row,normalViewport_.column,false))|ftxui::flex);
            lines.push_back(viewportLabel(normalViewport_,game.height(),game.width(),rows,cols));
            return ftxui::vbox(std::move(lines));
        });
    }
    void openResources(Page destination=Page::Main) {
        configReturn_=destination;
        if(normalSession_)normalSession_->pause();playbackTimer_.request_stop();
        if(state_.engine==Engine::CUDA) {
            state_.blockSelection=state_.cudaBlock==core::kCudaBlock8x8?0:state_.cudaBlock==core::kCudaBlock16x16?1:2;
            state_.page=Page::CudaBlocks;return;
        }
        if(state_.engine==Engine::MPI) {state_.mpiDraft=std::to_string(state_.mpiProcesses);state_.page=Page::MPIInput;}
        else state_.page=Page::Threads;
    }
    void selectMain() {
        switch(static_cast<MainItem>(state_.mainSelection)) {
            case MainItem::Didactic:startDidactic();break;
            case MainItem::Cluster:openCluster();break;
            case MainItem::Benchmark:state_.page=Page::BenchmarkMenu;break;
            case MainItem::Catalog:openCatalog();break;
            case MainItem::Engine:openEngines();break;
            case MainItem::Resources:openResources();break;
            case MainItem::Exit:requestExit();break;
        }
    }

    void selectBenchmarkOption() {
        switch (state_.benchmarkSelection) {
            case 0: state_.page = Page::ComparisonConfig; break;
            case 1: state_.page = Page::BenchmarkScaling; break;
            case 2: state_.page = Page::BenchmarkResults; break;
            default: break;
        }
    }

    void selectPattern() {catalogDetail_=true;state_.patternActionsFocused=false;}

    void usePattern() {
        if(!catalogPreview_.initial() || !catalogPreview_.entry()) {state_.message="Selecciona una entrada válida antes de usarla.";return;}
        if(experiment().snapshot().active()) {state_.message="Espera al experimento antes de cambiar la entrada.";return;}
        // Confirm the immutable validated initial input, never the current frame.
        if (clusterBenchmarkMode_ && state_.returnAfterCatalog == Page::ComparisonConfig)
            state_.input = catalogPreview_.takeInitial();
        else
            state_.input = *catalogPreview_.initial();
        state_.path = catalogPreview_.entry()->path;
        normalSession_.reset();normalViewport_={};cudaDidactic_={};cudaViewport_={};cudaDetail_=false;cudaCoverage_=false;cudaDetailRow_=0;
        if(state_.didactic && !state_.didactic->closed())state_.didactic->close();
        state_.message="Patrón confirmado: "+catalogPreview_.entry()->name+" · entrada inicial";
        leaveCatalog();state_.page=state_.returnAfterCatalog;
        if(state_.page==Page::Didactic)createDidactic();
        if (state_.page == Page::ClusterSetup)
            startClusterDidactic(*state_.input, std::filesystem::path(state_.path).filename().string());
        if(state_.page==Page::Simulation)startNormal();
        if(state_.page==Page::CudaDidactic)startCudaDidactic();
    }
    void selectPatternAction() {
        if(state_.patternActionSelection==0) {usePattern();return;}
        if(state_.patternActionSelection==1) {
            if(auto* session=catalogPreview_.session())session->pause();playbackTimer_.request_stop();
            state_.pathDraft.clear();pathReturnPage_=Page::Patterns;state_.page=Page::PathInput;return;
        }
        leaveCatalog();state_.page=state_.returnAfterCatalog;
    }

    void selectEngine() {
        const auto selection=isDidacticEngineMenu()?didacticEngineSelection_:state_.engineSelection;
        if(selection==4) {state_.page=configReturn_;return;}
        const Engine engines[]={Engine::Sequential,Engine::OpenMP,Engine::MPI,Engine::CUDA};
        if(isDidacticEngineMenu()) {
            if(selection==3) {
                hybridProcessesDraft_=std::to_string(hybridProcesses_);
                hybridThreadsDraft_=std::to_string(hybridThreads_);
                hybridInputError_.clear();
                state_.page=Page::HybridInput;
                hybridProcessesInput_->TakeFocus();
            } else createDidactic(engines[selection],state_.mpiProcesses);
            return;
        }
        if(applyNormalConfiguration(engines[selection],state_.cudaBlock)) {
            state_.message="Motor seleccionado: "+engineName(state_.engine);
            state_.page=configReturn_;
        }
    }

    void applyHybridDraft() {
        if(!state_.input) {
            hybridInputError_="Confirma un patrón para iniciar la captura.";
            return;
        }
        const auto processes=parseMPIProcesses(hybridProcessesDraft_);
        const auto threads=parseOpenMPThreadCount(hybridThreadsDraft_);
        if(!processes || *processes>mpi::maxTraceProcesses) {
            hybridInputError_="Procesos MPI entre 1 y "+std::to_string(mpi::maxTraceProcesses)+".";
            hybridProcessesInput_->TakeFocus();
            return;
        }
        if(!threads) {
            hybridInputError_="Hilos por rank entre 1 y "+std::to_string(kMaxOpenMPThreads)+".";
            hybridThreadsInput_->TakeFocus();
            return;
        }
        try {
            (void)mpi::trace_payload_size(state_.input->width,state_.input->height,*processes,{0,0,0},*threads);
        } catch(const std::exception& e) {
            hybridInputError_=e.what();return;
        }
        hybridProcesses_=*processes;
        hybridThreads_=*threads;
        createDidactic(Engine::MPI,*processes,*threads);
        state_.didactic->pause();
    }

    void applyMPIDraft() {
        const auto count = parseMPIProcesses(state_.mpiDraft);
        if (!count) { state_.message = "Error: P debe ser un entero entre 1 y 1024."; return; }
        if(normalSession_) {
            try {normalSession_->configure(state_.engine,*count,state_.cudaBlock);}
            catch(const std::exception& e) {state_.message=e.what();return;}
        }
        state_.mpiProcesses = *count;
        state_.message = "Procesos MPI: " + std::to_string(*count);
        state_.page = configReturn_;
    }

    void selectThreadOption() {
        if(state_.engine==Engine::Sequential)return;
        if (state_.threadSelection == 5) {
            state_.page = configReturn_;
            return;
        }
        if (state_.threadSelection == 4) {
            state_.threadDraft.clear();
            state_.page = Page::ThreadInput;
            return;
        }
        static constexpr int presets[] = {1, 2, 4, 8};
        state_.requestedThreads = presets[state_.threadSelection];
        omp_set_num_threads(state_.requestedThreads);
        state_.message = "Hilos OpenMP solicitados: " +
            std::to_string(state_.requestedThreads);
        state_.page = configReturn_;
    }

    void loadPathDraft() {
        try {
            auto input=loadInput(state_.pathDraft, clusterPatternPreflight());
            PatternEntry entry;entry.path=state_.pathDraft;entry.name=std::filesystem::path(entry.path).filename().string();
            entry.width=input.width;entry.height=input.height;entry.aliveCells=std::count(input.cells.begin(),input.cells.end(),1);
            entry.description="Archivo externo · candidato sin confirmar";
            catalogPreview_.selectValidated(std::move(entry),std::move(input));
            catalogViewport_={};detailRow_=0;catalogDetail_=true;state_.patternActionsFocused=false;
            state_.page=Page::Patterns;state_.message="Ruta validada; pulsa Usar patrón para confirmar.";
        } catch(const std::exception& error) {state_.message="Error al cargar: "+std::string(error.what())+" · se conserva el patrón confirmado";}
    }

    void applyThreadDraft() {
        const auto count = parseOpenMPThreadCount(state_.threadDraft);
        if (!count) {
            state_.message = "Error: introduce un entero entre 1 y " +
                std::to_string(kMaxOpenMPThreads) + ".";
            return;
        }
        state_.requestedThreads = *count;
        omp_set_num_threads(state_.requestedThreads);
        state_.message = "Hilos OpenMP solicitados: " +
            std::to_string(state_.requestedThreads);
        state_.page = configReturn_;
    }

    void startDidactic() {
        if(state_.engine==Engine::CUDA) {startCudaDidactic();return;}
        if (experiment().snapshot().active()) { state_.message = "Modo didáctico disponible al finalizar el experimento."; return; }
        if (!state_.input) {
            state_.returnAfterCatalog = Page::Didactic;
            refreshPatterns();
            state_.page = Page::Patterns;
            return;
        }
        createDidactic();
    }

    void resetMPIView() {
        mpiDidacticHelpReturn_=0; mpiDidacticView_=0; mpiDidacticRank_=0; mpiDidacticRow_=0; mpiDidacticCol_=0;
        mpiErrorDetails_=false;mpiSelectedRow_=0;mpiFollowRow_=false;
    }
    void createDidactic() {createDidactic(state_.engine,state_.mpiProcesses);}
    void createDidactic(Engine engine,int processes,int threadsPerRank=0) {
        didacticViewport_ = {};
        resetMPIView();
        state_.message.clear();
        if (!state_.input) return;
        if(!state_.didactic) state_.didactic=std::make_unique<DidacticController>([this]{screen_.PostEvent(Event::Custom);});
        auto options=defaultMPIOptions(processes);
        options.openMPThreads=threadsPerRank;
        state_.didactic->startPreparation(*state_.input,engine,state_.requestedThreads,std::move(options),
            engine==Engine::MPI ? (state_.input->height+processes-1)/processes-1 : 0,
            state_.input->width/2);
        state_.page = Page::Didactic;
    }

    void startBenchmark() {
        if(!catalogPreview_.drained()) {state_.message="Espera al cierre de la vista previa antes de medir.";return;}
        if(state_.didactic && state_.didactic->ownsMPISession()) {state_.message="Espera al cierre de la sesión didáctica MPI antes de medir.";return;}
        if(state_.didactic && state_.didactic->busy()) {state_.message="Espera al cierre o captura didáctica antes de medir.";return;}
        if (experiment().snapshot().active()) return;
        if (state_.benchmarkRunning) {
            state_.page = Page::Benchmark;
            return;
        }
        if (!state_.input) {
            state_.returnAfterCatalog = Page::BenchmarkMenu;
            refreshPatterns();
            state_.page = Page::Patterns;
            return;
        }
        if (benchmarkWorker_.joinable()) {
            benchmarkWorker_.join();
        }
        const InputData snapshot = *state_.input;
        const int threads = state_.requestedThreads;
        state_.benchmark.reset();
        state_.benchmarkRunning = true;
        state_.message.clear();
        state_.page = Page::Benchmark;
        benchmarkWorker_ = std::thread([this, snapshot, threads] {
            try {
                BenchmarkResult result = runBenchmark(snapshot, 20, 5, threads);
                {
                    std::lock_guard lock(benchmarkMutex_);
                    benchmarkResult_ = std::move(result);
                    benchmarkError_.clear();
                }
            } catch (const std::exception& error) {
                std::lock_guard lock(benchmarkMutex_);
                benchmarkResult_.reset();
                benchmarkError_ = error.what();
            }
            pendingEvents_.fetch_or(kBenchmarkEvent, std::memory_order_release);
            screen_.PostEvent(Event::Custom);
        });
    }

    void receiveBenchmarkResult() {
        if (!state_.benchmarkRunning) {
            return;
        }
        if (benchmarkWorker_.joinable()) {
            benchmarkWorker_.join();
        }
        {
            std::lock_guard lock(benchmarkMutex_);
            state_.benchmark = std::move(benchmarkResult_);
            if (!benchmarkError_.empty()) {
                state_.message = "Error en benchmark: " + benchmarkError_;
            } else {
                state_.message = "Benchmark finalizado.";
            }
            benchmarkError_.clear();
        }
        state_.benchmarkRunning = false;
    }

    bool handleShortcut(const std::string& key) {
        if (state_.page == Page::Main) {
            if (key == "0" || key == "q" || key == "Q") {
                requestExit();
                return true;
            }
            if (key == "c" || key == "C") {
                if (experiment().snapshot().active()) { state_.message = "Catálogo disponible al finalizar el experimento."; return true; }
                state_.returnAfterCatalog = Page::Main;
                refreshPatterns();
                state_.page = Page::Patterns;
                return true;
            }
            if (key == "1" || key == "b" || key == "B") {state_.page=Page::BenchmarkMenu;return true;}
            if (key == "v" || key == "V") {startNormal();return true;}
            if (key == "d" || key == "D") {startDidactic();return true;}
            if (key == "3" || key == "m" || key == "M") {openEngines();return true;}
            if (key == "4" || key == "r" || key == "R") {openResources();return true;}
        }
        if (state_.page == Page::Patterns) {
            if (key == "m" || key == "M") {
                if(auto* session=catalogPreview_.session())session->pause();playbackTimer_.request_stop();
                state_.pathDraft.clear();
                pathReturnPage_ = Page::Patterns;
                destinationAfterPath_ = state_.returnAfterCatalog;
                state_.page = Page::PathInput;
                return true;
            }
            if (key == "x" || key == "X" || key == "0") {
                leaveCatalog();state_.page = state_.returnAfterCatalog;
                return true;
            }
        }
        if(state_.page==Page::CudaBlocks && (key=="1"||key=="2"||key=="3")) {
            state_.blockSelection=key=="1"?0:key=="2"?1:2;selectCudaBlock();return true;
        }
        if (state_.page == Page::Engines) {
            auto& selection=isDidacticEngineMenu()?didacticEngineSelection_:state_.engineSelection;
            if(!isDidacticEngineMenu() && (key=="g"||key=="G")) {selection=3;selectEngine();return true;}
            if (key == "m" || key == "M") { selection = 2; selectEngine(); return true; }

            if (key == "s" || key == "S") {
                selection = 0;
                selectEngine();
                return true;
            }
            if (key == "o" || key == "O") {
                selection = 1;
                selectEngine();
                return true;
            }
        }
        if (state_.page == Page::Threads) {
            if(state_.engine==Engine::Sequential)return false;
            if (key == "1" || key == "2" || key == "4" || key == "8") {
                state_.threadSelection = key == "1" ? 0 : key == "2" ? 1 :
                    key == "4" ? 2 : 3;
                selectThreadOption();
                return true;
            }
            if (key == "c" || key == "C") {
                state_.threadSelection = 4;
                selectThreadOption();
                return true;
            }
        }
        if (state_.page == Page::Benchmark && (key == "x" || key == "X" || key == "q" || key == "Q")) {
            goBack();
            return true;
        }
        return false;
    }

    void goBack() {
        switch (state_.page) {
            case Page::Main:
                requestExit();
                break;
            case Page::Cluster:
                if (clusterSession_->snapshot().active()) clusterSession_->close();
                else state_.page = Page::Main;
                break;
            case Page::ClusterSetup:
                state_.page = Page::Cluster;
                break;
            case Page::ClusterDidactic:
                leaveClusterDidactic();
                break;
            case Page::Patterns:
                if(catalogDetail_) {catalogDetail_=false;return;}
                leaveCatalog();state_.page = state_.returnAfterCatalog;break;
            case Page::CudaDidactic:
            case Page::Simulation:
                if(normalSession_)normalSession_->pause();playbackTimer_.request_stop();state_.page=Page::Main;break;
            case Page::CudaBlocks:
            case Page::Engines:
            case Page::Threads:
                state_.page=configReturn_;break;
            case Page::BenchmarkMenu:
                state_.page = Page::Main;
                break;
            case Page::ExperimentExecution:
                if (clusterBenchmarkMode_) {
                    if (experiment().snapshot().active()) {
                        // First Esc asks; Esc on the question is "No"; once cancelling,
                        // Esc closes the group at once (as before).
                        if (cancelClusterBenchmark_) clusterSession_->close();
                        else clusterCancelAsking_ = !clusterCancelAsking_;
                    } else returnToCluster();
                    break;
                }
                state_.page = experiment().snapshot().description.scaling
                    ? Page::BenchmarkScaling : Page::ComparisonConfig;
                break;
            case Page::ComparisonConfig:
                if (clusterBenchmarkMode_) { returnToCluster(); break; }
                [[fallthrough]];
            case Page::Benchmark:
            case Page::BenchmarkScaling:
            case Page::BenchmarkResults:
                state_.page = Page::BenchmarkMenu;
                break;
            case Page::PathInput:
                state_.page = pathReturnPage_;
                break;
            case Page::MPIInput:
                state_.page = configReturn_; break;
            case Page::HybridInput:
                state_.page=Page::Engines;break;
            case Page::ThreadInput:
                state_.page = Page::Threads;
                break;
            case Page::Didactic:
                playbackTimer_.request_stop();
                if (state_.didactic) {
                    state_.didactic->close();
                }
                state_.page = Page::Main;
                break;
        }
    }

    void makeClusterForm() {
        ftxui::InputOption input;
        input.multiline = false;
        clusterFields_ = {ftxui::Input(&clusterDraft_.ip, input), ftxui::Input(&clusterDraft_.port, input)};
        ftxui::ButtonOption button = ftxui::ButtonOption::Simple();
        button.transform = [](const ftxui::EntryState& entry) {
            auto label = ftxui::text("[ " + entry.label + " ]") | ftxui::bold;
            if (!entry.focused) return label;
            return colorsEnabled() ? label | ftxui::bgcolor(identityCyan()) |
                ftxui::color(ftxui::Color::RGB(25, 32, 38)) : label | ftxui::inverted;
        };
        clusterButton_ = ftxui::Button("Abrir lobby", [this] {
            clusterScroll_ = 0;
            clusterInputError_ = clusterSession_->start(clusterDraft_);
        }, button);
        clusterForm_ = ftxui::Container::Vertical({clusterFields_[0], clusterFields_[1], clusterButton_});
        Add(clusterForm_);
        // Disabled look while the lobby has no client; the session also refuses it.
        ftxui::ButtonOption startButton = button;
        startButton.transform = [this](const ftxui::EntryState& entry) {
            auto label = ftxui::text("[ " + entry.label + " ]") | ftxui::bold;
            if (!clusterCanStart()) return label | ftxui::dim;
            if (!entry.focused) return label;
            return colorsEnabled() ? label | ftxui::bgcolor(identityCyan()) |
                ftxui::color(ftxui::Color::RGB(25, 32, 38)) : label | ftxui::inverted;
        };
        clusterStartButton_ = ftxui::Button("Iniciar cluster", [this] { startClusterGroup(); }, startButton);
        Add(clusterStartButton_);

        clusterDidacticButton_ = ftxui::Button("Visualización didáctica", [this] {
            clusterSetupError_.clear();
            state_.page = Page::ClusterSetup;
            clusterCatalogButton_->TakeFocus();
        }, button);
        clusterBenchmarkButton_ = ftxui::Button("Benchmark", [this] {
            if (clusterSession_->snapshot().phase != ClusterPhase::Ready) return;
            if (experiment_->snapshot().active()) {
                clusterInputError_ = "Espera a que termine el Benchmark local.";
                return;
            }
            clusterInputError_.clear();
            if (!clusterBenchmark_) {
                clusterBenchmark_ = std::make_unique<ExperimentExecution>([this] { screen_.PostEvent(Event::Custom); },
                    [this](const ExecutionRequest& request, const ExperimentExecution::PhasePublisher& phase) {
                        return runClusterBenchmark(*clusterSession_, request, phase, [this] {
                            return cancelClusterBenchmark_.load();
                        }, &clusterLive_);
                    }, true);
            }
            clusterBenchmarkMode_ = true;
            state_.page = Page::ComparisonConfig;
            clusterBenchmarkForm_->TakeFocus();
        }, button);
        clusterReadyActions_ = ftxui::Container::Horizontal({clusterDidacticButton_, clusterBenchmarkButton_});
        Add(clusterReadyActions_);
        clusterCatalogButton_ = ftxui::Button("Catálogo de patrones / ruta manual", [this] {
            openCatalog(Page::ClusterSetup);
        }, button);
        ftxui::Components setup{clusterCatalogButton_};
        for (std::size_t i = 0; i < clusterGeneratorFields_.size(); ++i) {
            clusterGeneratorFields_[i] = ftxui::Input(&clusterGenerator_.values[i], input);
            setup.push_back(clusterGeneratorFields_[i]);
        }
        clusterGenerateButton_ = ftxui::Button("Generar e iniciar", [this] {
            std::array<std::string, kExperimentFieldCount> errors;
            const auto generated = parseGeneratedBoard(clusterGenerator_.values, errors);
            for (const auto& error : errors) {
                if (!error.empty()) {
                    clusterSetupError_ = error;
                    return;
                }
            }
            try {
                if (mpi::checked_cell_count(generated.width, generated.height) > mpi::windowInputCells)
                    throw std::runtime_error("El tablero supera el límite de entrada MPI.");
                startClusterDidactic(generated, "Tablero generado");
            } catch (const std::exception& error) {
                clusterSetupError_ = error.what();
            }
        }, button);
        setup.push_back(clusterGenerateButton_);
        clusterSetupForm_ = ftxui::Container::Vertical(std::move(setup));
        Add(clusterSetupForm_);
    }

    void openCluster() {
        if (!clusterSession_) {
            clusterSession_ = std::make_unique<ClusterSession>([this] { screen_.PostEvent(Event::Custom); });
            clusterSession_->loadDefaults();
        }
        clusterScroll_ = 0;
        state_.message.clear();
        state_.page = Page::Cluster;
        clusterFields_.front()->TakeFocus();
    }

    bool clusterCanStart() const {
        if (!clusterSession_) return false;
        const auto state = clusterSession_->snapshot();
        return state.phase == ClusterPhase::Lobby && state.lobby.size() >= kMinClusterClients;
    }

    void startClusterGroup() {
        clusterScroll_ = 0;
        clusterInputError_ = clusterSession_->startGroup();
    }

    bool handleClusterEvent(const Event& event) {
        const auto state = clusterSession_->snapshot();
        if (event == Event::Escape) {
            goBack();
            return true;
        }
        if (state.phase == ClusterPhase::Lobby) {
            if (event == Event::Return || (event.is_character() &&
                (event.character() == "i" || event.character() == "I"))) {
                startClusterGroup();
                return true;
            }
        }
        if (state.phase == ClusterPhase::Ready) {
            if (event == Event::Tab || event == Event::TabReverse) {
                (clusterBenchmarkButton_->Focused() ? clusterDidacticButton_ : clusterBenchmarkButton_)->TakeFocus();
                return true;
            }
            if (event == Event::Return || event == Event::ArrowLeft || event == Event::ArrowRight)
                return clusterReadyActions_->OnEvent(event);
        }
        if (event == Event::PageUp || event == Event::PageDown || (state.active() &&
            (event == Event::ArrowUp || event == Event::ArrowDown))) {
            const int page = std::max(1, clusterPageRows_ - 1);
            const int delta = event == Event::PageUp ? -page : event == Event::PageDown ? page :
                event == Event::ArrowUp ? -1 : 1;
            clusterScroll_ = std::max(0, clusterScroll_ + delta);
            return true;
        }
        if (state.active()) return true;
        const auto before = clusterDraft_;
        const bool handled = clusterForm_->OnEvent(event);
        if (before.ip != clusterDraft_.ip || before.port != clusterDraft_.port) clusterInputError_.clear();
        return handled;
    }

    static std::string clusterPhaseLabel(ClusterPhase phase) {
        switch (phase) {
            case ClusterPhase::Setup: return {};
            case ClusterPhase::Loading: return "Cargando configuración";
            case ClusterPhase::Lobby: return "Lobby abierto";
            case ClusterPhase::Publishing: return "Publicando plan";
            case ClusterPhase::Connecting: return "Conectando por MPI";
            case ClusterPhase::Ready: return "Grupo listo";
            case ClusterPhase::Closing: return "Cerrando sesión";
            case ClusterPhase::Closed: return "Sesión cerrada";
            case ClusterPhase::Cancelled: return "Sesión cancelada";
            case ClusterPhase::Error: return "Error de sesión";
        }
        return {};
    }

    Element renderCluster() {
        const auto state = clusterSession_->snapshot();
        ftxui::Elements content;
        auto status = clusterPhaseLabel(state.phase);
        if (state.phase == ClusterPhase::Ready) status += " · P=" + std::to_string(state.members.size());
        if (state.phase == ClusterPhase::Lobby)
            status += " · " + std::to_string(state.lobby.size() + 1) + (state.lobby.empty() ? " nodo (" : " nodos (") +
                std::to_string(state.lobby.size()) + (state.lobby.size() == 1 ? " cliente" : " clientes") + " + servidor)";
        if (!status.empty()) content.push_back(heading(std::move(status)));
        if (state.phase == ClusterPhase::Lobby) {
            content.push_back(ftxui::paragraph(clusterDraft_.ip + ":" + clusterDraft_.port +
                " · sin plazo de espera · el tamaño del grupo se fija al iniciar"));
            content.push_back(clusterStartButton_->Render());
            if (!clusterCanStart())
                content.push_back(ftxui::paragraph("Se necesita al menos 1 cliente conectado (2 nodos en total).") |
                    ftxui::dim);
        } else if (state.active() && state.phase != ClusterPhase::Loading) {
            auto endpoint = clusterDraft_.ip + ":" + clusterDraft_.port;
            content.push_back(ftxui::paragraph(endpoint + " · " + std::to_string(state.members.size()) + " nodos"));
            if (state.planAvailable &&
                (state.phase != ClusterPhase::Ready || controls::terminalSize().columns >= 50))
                content.push_back(ftxui::text("Plan disponible"));
        }
        if (state.phase == ClusterPhase::Ready) {
            if (controls::terminalSize().columns < 50)
                content.push_back(ftxui::vbox({clusterDidacticButton_->Render(), clusterBenchmarkButton_->Render()}));
            else content.push_back(ftxui::hbox({clusterDidacticButton_->Render(), ftxui::text("   "),
                clusterBenchmarkButton_->Render()}));
            if (!clusterInputError_.empty()) content.push_back(ftxui::paragraph(clusterInputError_));
        }
        if (!state.active()) {
            constexpr std::array labels{"IP del servidor", "Puerto"};
            for (std::size_t i = 0; i < labels.size(); ++i) {
                content.push_back(ftxui::hbox({ftxui::text(std::string(labels[i]) + ": ") |
                    ftxui::size(ftxui::WIDTH, ftxui::EQUAL, 24), clusterFields_[i]->Render() | ftxui::flex}));
            }
            content.push_back(clusterButton_->Render());
        }
        content.push_back(ui::allocatedElement([this, state](int width, int height) {
            didactic_view::Blocks blocks;
            const auto message = clusterInputError_.empty() ? state.message : clusterInputError_;
            if (!message.empty()) blocks.push_back({message, {}, true});
            const auto command = clusterClientCommand(clusterDraft_);
            const auto addCommand = [&] {
                if (command.empty()) return;
                blocks.push_back({"Comando para cada cliente · desde la raíz del repositorio", {}, true});
                blocks.push_back({command, {}});
            };
            const auto column = [](const std::string& value, int size) {
                const auto text = fitContextLabel(value, size);
                return text + std::string(size - ftxui::string_width(text), ' ');
            };
            if (state.phase == ClusterPhase::Lobby) {
                // Same table layout as the group members below.
                const int nameWidth = std::max(24, width - 48);
                const bool wideLobby = width >= 80;
                if (wideLobby) blocks.push_back({column("Nodo", 7) + column("Equipo", nameWidth) +
                    column("Rol", 11) + column("IP ZeroTier", 17) + "Estado", {}, true});
                const auto addPeer = [&](const std::string& node, const std::string& name, const std::string& role,
                                         const std::string& ip, const std::string& peerState) {
                    if (wideLobby) {
                        blocks.push_back({column(node, 7) + column(name, nameWidth) + column(role, 11) +
                            column(ip, 17) + peerState, {}});
                    } else {
                        blocks.push_back({"Nodo " + node + " · " + role + " · " + name, {}, true});
                        blocks.push_back({"IP: " + ip + " · " + peerState, {}});
                    }
                };
                addPeer("0", "Este equipo", "Servidor", clusterDraft_.ip, "Lobby abierto");
                for (const auto& peer : state.lobby)
                    addPeer("—", peer.hostname, "Cliente", peer.ip, peer.state);
                if (state.lobby.empty())
                    blocks.push_back({"Aún no hay clientes. Ejecuta el comando en cada equipo; "
                                      "se reintentan solos hasta que el servidor esté arriba.", {}});
                addCommand();
            }
            const int teamWidth = std::max(24, width - 65);
            const bool wide = width >= 97 && std::none_of(state.members.begin(), state.members.end(),
                [&](const ClusterMember& member) { return ftxui::string_width(member.hostname) >= teamWidth; });
            const bool showMembers = !state.members.empty() && state.active() && state.phase != ClusterPhase::Lobby;
            if (state.phase != ClusterPhase::Lobby && (!showMembers || state.phase != ClusterPhase::Ready)) addCommand();
            if (showMembers) {
                if (wide) blocks.push_back({column("Nodo", 7) + column("Equipo", teamWidth) +
                    column("Rol", 11) + column("IP anunciada", 17) + column("Rank", 9) + "Estado", {}, true});
                for (std::size_t i = 0; i < state.members.size(); ++i) {
                    const auto& member = state.members[i];
                    const auto node = std::to_string(i);
                    const std::string role = i == 0 ? "Servidor" : "Cliente";
                    const std::string rank = member.rank ? std::to_string(*member.rank) : "—";
                    const std::string ip = member.ip.empty() ? "No disponible" : member.ip;
                    const std::string name = member.hostname.empty() ? "No disponible" : member.hostname;
                    const std::string connection = member.rank ? "Confirmado" :
                        member.connected ? "MPI conectado" :
                        i > 0 ? "Conectando" : state.planAvailable ? "En espera" : "Preparando";
                    if (wide) {
                        blocks.push_back({column(node, 7) + column(name, teamWidth) + column(role, 11) +
                            column(ip, 17) + column(rank, 9) + connection, {}});
                    } else {
                        blocks.push_back({"Nodo " + node + " · " + role + " · Rank " + rank, {}, true});
                        blocks.push_back({"Equipo: " + name + " · IP: " + ip, {}});
                        blocks.push_back({"Estado: " + connection, {}});
                    }
                }
                if (state.phase == ClusterPhase::Ready) addCommand();
            }
            auto rows = mpiDidacticRows(blocks, std::max(1, width));
            auto visible = std::max(1, height);
            const bool scroll = static_cast<int>(rows.size()) > visible && visible > 1;
            if (scroll) --visible;
            clusterPageRows_ = visible;
            const auto total = static_cast<int>(rows.size());
            clusterScroll_ = std::clamp(clusterScroll_, 0, std::max(0, total - visible));
            const auto end = std::min(total, clusterScroll_ + visible);
            ftxui::Elements shown;
            for (int i = clusterScroll_; i < end; ++i) shown.push_back(std::move(rows[i]));
            if (scroll) shown.push_back(ftxui::text("Líneas " + std::to_string(clusterScroll_ + 1) + "–" +
                std::to_string(end) + "/" + std::to_string(total) + " · PgUp/PgDn") | ftxui::dim);
            return ftxui::vbox(std::move(shown));
        }) | ftxui::flex);
        return panel("Sesión del clúster", ftxui::vbox(std::move(content)));
    }

    Element renderClusterSetup() {
        ftxui::Elements rows{clusterCatalogButton_->Render()};
        if (controls::terminalSize().rows >= 23) rows.push_back(ftxui::separator());
        if (controls::terminalSize().rows >= 20) rows.push_back(heading("Tablero generado"));
        constexpr std::array labels{"Ancho", "Alto", "Densidad (%)", "Semilla"};
        for (std::size_t i = 0; i < labels.size(); ++i)
            rows.push_back(ftxui::hbox({ftxui::text(std::string(labels[i]) + ": ") |
                ftxui::size(ftxui::WIDTH, ftxui::EQUAL, 16), clusterGeneratorFields_[i]->Render() | ftxui::flex}));
        rows.push_back(clusterGenerateButton_->Render());
        if (!clusterSetupError_.empty())
            rows.push_back(ftxui::paragraph(clusterSetupError_) | ftxui::color(ftxui::Color::Red));
        return panel("Entrada · Visualización didáctica", ftxui::vbox(std::move(rows)));
    }

    void startClusterDidactic(ClusterSession::Operation operation, std::string name) {
        playbackTimer_.request_stop();
        pendingEvents_.fetch_and(~kPlaybackEvent, std::memory_order_acq_rel);
        const auto group = clusterSession_->snapshot();
        const auto ticket = clusterSession_->submit(std::move(operation));
        if (!ticket) {
            clusterSetupError_ = "El grupo no está disponible para cargar la entrada.";
            return;
        }
        clusterPlayback_ = {};
        clusterPlayback_.label = std::move(name);
        clusterPlayback_.ticket = ticket;
        clusterPlayback_.members = group.members;
        clusterPlayback_.loading = true;
        state_.message.clear();
        state_.page = Page::ClusterDidactic;
    }

    void armClusterPlayback() {
        const auto& playback = clusterPlayback_;
        if (playback.playing && !playback.ticket && !playback.leaving)
            schedulePlaybackTick(std::chrono::milliseconds(static_cast<int>(2000. / playback.speed)));
    }

    void requestClusterStep() {
        auto& playback = clusterPlayback_;
        if (!playback.width || playback.ticket || playback.leaving) return;
        playback.requested = playback.window;
        playback.requested.generation = playback.generation;
        playback.ticket = clusterSession_->submit(playback.requested);
        if (!playback.ticket) {
            playback.playing = false;
            playback.error = "El grupo no está disponible para capturar.";
        } else playback.error.clear();
    }

    void advanceClusterStage() {
        auto& playback = clusterPlayback_;
        if (playback.ticket || playback.leaving) return;
        if (playback.trace && playback.stage + 1 < didactic_view::clusterStages.size()) ++playback.stage;
        else requestClusterStep();
        playback.scroll = 0;
    }

    void resetClusterBoard() {
        auto& playback = clusterPlayback_;
        playback.trace.reset();
        playback.stage = 0;
        playback.scroll = 0;
        playback.loading = true;
        playback.ticket = clusterSession_->submit(ClusterSession::Reset{});
        if (!playback.ticket) {
            playback.loading = false;
            playback.error = "El grupo no está disponible para reiniciar.";
        }
    }

    void pollClusterDidactic() {
        auto& playback = clusterPlayback_;
        const auto group = clusterSession_->snapshot();
        if (group.phase == ClusterPhase::Closing) return;
        if (group.phase != ClusterPhase::Ready) {
            playback.ticket.reset();
            playback.playing = false;
            playback.loading = false;
            playback.error = group.message.empty() ? "Se perdió el grupo MPI." : group.message;
        }
        if (playback.ticket && group.result && group.result->id == *playback.ticket) {
            playback.ticket.reset();
            const bool wasLoading = std::exchange(playback.loading, false);
            if (!playback.leaving) {
                if (std::exchange(playback.restart, false)) {
                    resetClusterBoard();
                } else if (!group.result->error.empty()) {
                    playback.playing = false;
                    playback.error = group.result->error;
                } else if (wasLoading && group.result->width) {
                    const bool newBoard = !playback.width;
                    playback.width = group.result->width;
                    playback.height = group.result->height;
                    playback.population = group.result->population;
                    playback.generation = 0;
                    if (newBoard) {
                        const auto first = mpi::partition_rows(playback.height, playback.members.size(), 0);
                        playback.window.row = first.endRow() > mpi::windowRows / 2
                            ? std::min(first.endRow() - mpi::windowRows / 2,
                                       playback.height - std::min(playback.height, mpi::windowRows)) : 0;
                    }
                    requestClusterStep();
                } else if (const auto& trace = group.result->trace;
                           trace && trace->width == playback.width && trace->height == playback.height &&
                           trace->selection == playback.requested) {
                    playback.trace = *trace;
                    playback.generation = trace->selection.generation + 1;
                    playback.population = trace->aliveAfter;
                    playback.stage = 0;
                    playback.scroll = 0;
                    armClusterPlayback();
                } else {
                    playback.playing = false;
                    playback.error = "La respuesta MPI no corresponde a la ventana solicitada.";
                }
            }
        }
        if (playback.leaving && !playback.ticket) {
            clusterPlayback_ = {};
            clusterScroll_ = 0;
            state_.page = Page::Cluster;
        }
    }

    void leaveClusterDidactic() {
        auto& playback = clusterPlayback_;
        if (playback.leaving) {
            clusterSession_->close();
            return;
        }
        playbackTimer_.request_stop();
        pendingEvents_.fetch_and(~kPlaybackEvent, std::memory_order_acq_rel);
        playback.leaving = true;
        playback.playing = false;
        if (playback.ticket) clusterSession_->limitPendingWait();
        pollClusterDidactic();
    }

    bool handleClusterDidactic(const Event& event) {
        auto& playback = clusterPlayback_;
        if (event == Event::Escape) {
            leaveClusterDidactic();
            return true;
        }
        if (playback.leaving) return true;
        if (event == Event::PageUp || event == Event::PageDown || event == Event::Home || event == Event::End) {
            const int page = std::max(1, playback.pageRows - 1);
            const int maxOffset = playback.maxScroll;
            playback.scroll = event == Event::Home ? 0 : event == Event::End ? maxOffset :
                std::clamp(playback.scroll + (event == Event::PageDown ? page : -page), 0, maxOffset);
            return true;
        }
        if (playback.width && (event == Event::ArrowUp || event == Event::ArrowDown ||
                               event == Event::ArrowLeft || event == Event::ArrowRight)) {
            auto& window = playback.window;
            const auto move = [](std::size_t& offset, std::size_t end, bool forward) {
                offset = forward ? std::min(offset + 1, end) : offset ? offset - 1 : 0;
            };
            if (event == Event::ArrowUp || event == Event::ArrowDown)
                move(window.row, playback.height - std::min(playback.height, mpi::windowRows), event == Event::ArrowDown);
            else move(window.column, playback.width - std::min(playback.width, mpi::windowColumns), event == Event::ArrowRight);
            playback.scroll = 0;
            return true;
        }
        if (!event.is_character()) return true;
        const auto key = event.character();
        if (key == " " || key == "p" || key == "P") {
            playback.playing = !playback.playing;
            if (playback.playing) armClusterPlayback();
            else {
                playbackTimer_.request_stop();
                pendingEvents_.fetch_and(~kPlaybackEvent, std::memory_order_acq_rel);
            }
        } else if ((key == "n" || key == "N") && !playback.playing) {
            advanceClusterStage();
        } else if ((key == "r" || key == "R") && playback.width) {
            playbackTimer_.request_stop();
            pendingEvents_.fetch_and(~kPlaybackEvent, std::memory_order_acq_rel);
            playback.playing = false;
            playback.error.clear();
            playback.trace.reset();
            if (playback.ticket) playback.restart = true;
            else resetClusterBoard();
        } else if (key == "v" || key == "V") {
            if (playback.view == 1) playback.previousView = playback.view;
            playback.view = (playback.view + 1) % 3;
            playback.scroll = 0;
        } else if (key == "d" || key == "D") {
            if (playback.view == 2) playback.view = playback.previousView;
            else { playback.previousView = playback.view; playback.view = 2; }
            playback.scroll = 0;
        } else if ((key == "[" || key == "]") && playback.width) {
            const auto size = static_cast<int>(playback.members.size());
            auto& window = playback.window;
            window.rank = (window.rank + size + (key == "]" ? 1 : -1)) % size;
            const auto part = mpi::partition_rows(playback.height, size, window.rank);
            if (!part.empty() && (window.row >= part.endRow() || window.row + mpi::windowRows <= part.firstRow))
                window.row = std::min(part.firstRow, playback.height - std::min(playback.height, mpi::windowRows));
            playback.scroll = 0;
        } else if (key == "+" || key == "=" || key == "-") {
            playback.speed = std::clamp(playback.speed * (key == "-" ? 0.5 : 2.0), 0.25, 8.0);
            armClusterPlayback();
        }
        return true;
    }

    Element renderClusterDidactic() {
        auto& playback = clusterPlayback_;
        const auto stage = didactic_view::clusterStages[playback.stage];
        const auto visible = playback.trace ? playback.trace->selection.generation +
            (stage == DidacticStage::GenerationResult) : playback.generation;
        const bool preparingBoard = playback.restart || playback.loading;
        const bool closing = playback.leaving && clusterSession_->snapshot().phase == ClusterPhase::Closing;
        const auto label = closing ? "Cerrando sesión · esperando confirmación" :
            playback.leaving ? "Volviendo a la sesión · esperando confirmación" :
            preparingBoard ? "Preparando G0" :
            playback.ticket ? "Capturando" : playback.playing ? "Reproduciendo" : "En pausa";
        const auto generation = std::string("Visible: ") + (preparingBoard ? "—" : "G" + std::to_string(visible)) +
            " · Capturada: " + (playback.trace ? "G" + std::to_string(playback.generation) : "—");
        static constexpr std::array views{"global", "local", "ayuda"};
        ftxui::Elements status{heading(label), ftxui::text(generation),
            ftxui::paragraph("Paso " + std::to_string(playback.stage + 1) + " de 6 · " + didactic_view::stage(stage)),
            ftxui::paragraph("Vista " + std::string(views[playback.view]) + " · " + playback.label)};
        if (!playback.error.empty())
            status.push_back(ftxui::paragraph(playback.error) | ftxui::color(ftxui::Color::Red));
        status.push_back(ui::allocatedElement([this, stage](int w, int h) {
            return renderClusterCapture(stage, w, h);
        }) | ftxui::flex);
        return panel("DIDÁCTICA MPI · CLÚSTER", ftxui::vbox(std::move(status)));
    }

    Element renderClusterCapture(DidacticStage stage, int width, int height) {
        auto& p = clusterPlayback_;
        if (!p.width) return ftxui::text("Esperando la entrada del grupo MPI.");
        const int size = static_cast<int>(p.members.size());
        const auto part = mpi::partition_rows(p.height, size, p.window.rank);
        const auto& window = p.window;
        const auto position = "Ventana filas " +
            didactic_view::rowRange(window.row, std::min(window.row + mpi::windowRows, p.height)) +
            " · col. " + didactic_view::rowRange(window.column, std::min(window.column + mpi::windowColumns, p.width));
        const bool sameWindow = p.trace && p.trace->selection.row == window.row &&
            p.trace->selection.column == window.column;

        didactic_view::Blocks global, local;
        didactic_view::heading(global, "GLOBAL");
        didactic_view::text(global, position);
        if (p.trace) didactic_view::clusterGlobal(global, *p.trace, stage, size, sameWindow);
        else didactic_view::text(global, "Tablero " + std::to_string(p.width) + " × " + std::to_string(p.height) +
                                 " · Células vivas: " + std::to_string(p.population));

        const auto& member = p.members[window.rank];
        didactic_view::heading(local, p.view == 2 ? "AYUDA MPI" : "LOCAL");
        didactic_view::text(local, "Equipo: " + (member.hostname.empty() ? std::string("No disponible") : member.hostname) +
                            " · Rank " + std::to_string(window.rank));
        didactic_view::clusterPartition(local, part);
        didactic_view::text(local, position);
        if (p.trace) didactic_view::clusterLocal(local, *p.trace, stage, part, sameWindow, p.view == 2);

        const bool paired = width >= 110 && height >= 14 && p.view != 2;
        std::vector<std::vector<Element>> columns;
        if (p.view == 0 || paired) columns.push_back(mpiDidacticRows(global, paired ? width / 2 - 1 : width, 0));
        if (p.view != 0 || paired) columns.push_back(mpiDidacticRows(local, paired ? width / 2 - 1 : width, 0));
        const int visible = std::max(1, height - 1);
        int total = 0;
        for (const auto& column : columns) total = std::max(total, static_cast<int>(column.size()));
        p.pageRows = visible;
        p.maxScroll = std::max(0, total - visible);
        p.scroll = std::clamp(p.scroll, 0, p.maxScroll);
        ftxui::Elements panels;
        for (auto& column : columns) {
            const auto first = std::min(p.scroll, static_cast<int>(column.size()));
            const auto end = std::min(first + visible, static_cast<int>(column.size()));
            if (!panels.empty()) panels.push_back(ftxui::separator());
            auto panel = ftxui::vbox(ftxui::Elements(column.begin() + first, column.begin() + end)) | ftxui::flex;
            if (paired) panel = panel | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, width / 2 - 1);
            panels.push_back(std::move(panel));
        }
        return ftxui::vbox({ftxui::hbox(std::move(panels)) | ftxui::flex,
            ftxui::text("Líneas " + std::to_string(p.scroll + 1) + "–" +
                std::to_string(std::min(total, p.scroll + visible)) + "/" + std::to_string(total) +
                " · PgUp/PgDn") | ftxui::dim});
    }

    Element renderMain() {
        // Only presentation lives here. The existing Menu still owns selection
        // and dispatch; headings and descriptions never introduce focus stops.
        return ui::allocatedElement([this](int width,int height) {
            const int menuWidth=std::min(width,88);
            const bool framed=height>=14;
            const int chrome=framed?4:0; // borders, title and title separator
            const int baseHeight=static_cast<int>(mainItems_.size())+4;
            const int descriptionRows=static_cast<int>(mainItems_.size())-1;
            const bool descriptions=menuWidth>=64 && height>=chrome+baseHeight+descriptionRows;
            int naturalHeight=chrome+baseHeight+(descriptions?descriptionRows:0);
            const bool sectionGaps=height>=naturalHeight+2;
            if(sectionGaps)naturalHeight+=2;
            const bool verticalPadding=framed && height>=naturalHeight+2;
            if(verticalPadding)naturalHeight+=2;
            const int margin=menuWidth>=80?2:menuWidth>=46?1:0;
            const std::array<std::string,7> help{"Comprender cómo calcula cada motor","Conectar equipos por MPI","Comparar rendimiento y escalabilidad",
                "Explorar, reproducir y elegir un patrón","Secuencial, OpenMP o MPI","Recursos según el motor",""};
            const auto primary=ftxui::Color::RGB(25,32,38);
            const auto secondary=ftxui::Color::RGB(168,180,188);
            const auto selectedSecondary=ftxui::Color::RGB(40,55,65);
            std::vector<Element> rows;
            if(verticalPadding)rows.push_back(ftxui::text(""));
            for(int i=0;i<static_cast<int>(mainItems_.size());++i) {
                const auto item=static_cast<MainItem>(i);
                if(item==MainItem::Didactic || item==MainItem::Catalog || item==MainItem::Engine) {
                    if(item!=MainItem::Didactic && sectionGaps)rows.push_back(ftxui::text(""));
                    rows.push_back(heading(item==MainItem::Didactic?"MODOS PRINCIPALES":
                        item==MainItem::Catalog?"EXPLORAR PATRONES":"CONFIGURACIÓN"));
                }
                if(item==MainItem::Exit)rows.push_back(ftxui::separator());
                const bool selected=state_.mainSelection==i;
                auto name=ftxui::text(std::string(selected?"> ":"  ")+mainItems_[i])|ftxui::bold;
                if(colorsEnabled() && selected)name=name|ftxui::color(primary);
                std::vector<Element> lines{std::move(name)};
                if(descriptions && !help[i].empty()) {
                    auto description=ftxui::text("    "+help[i]);
                    if(colorsEnabled())description=description|ftxui::color(selected?selectedSecondary:secondary);
                    else if(!selected)description=description|ftxui::dim;
                    lines.push_back(std::move(description));
                }
                auto block=ftxui::vbox(std::move(lines));
                if(selected)block=colorsEnabled()?block|ftxui::bgcolor(identityCyan()):block|ftxui::inverted;
                rows.push_back(std::move(block));
            }
            if(verticalPadding)rows.push_back(ftxui::text(""));
            auto body=ftxui::hbox({ftxui::text(std::string(margin,' ')),ftxui::vbox(std::move(rows))|ftxui::flex,
                ftxui::text(std::string(margin,' '))});
            Element menu=framed?ftxui::vbox({heading("MENÚ PRINCIPAL"),ftxui::separator(),std::move(body)})|ftxui::border:std::move(body);
            menu=menu|ftxui::size(ftxui::WIDTH,ftxui::EQUAL,menuWidth);
            // Let the unused terminal area remain outside the natural-height
            // panel, rather than stretching options or the area below Salir.
            return ftxui::vbox({ftxui::hbox({ftxui::filler(),std::move(menu),ftxui::filler()})|
                ftxui::size(ftxui::HEIGHT,ftxui::EQUAL,naturalHeight),ftxui::filler()});
        });
    }

    Element scrollDetail(std::vector<Element> rows) {
        detailRow_ = std::clamp(detailRow_, 0, std::max(0, static_cast<int>(rows.size()) - 1));
        if (!rows.empty()) rows[static_cast<std::size_t>(detailRow_)] = rows[static_cast<std::size_t>(detailRow_)] | ftxui::focus;
        return ftxui::vbox(std::move(rows)) | ftxui::yframe | ftxui::xflex | ftxui::yflex_shrink;
    }

    Element viewportLabel(const ui::BoardViewport& view, std::size_t height, std::size_t width,
                          std::size_t rows, std::size_t columns) {
        return ftxui::text("Viewport: filas " + std::to_string(view.row + 1) + "–" +
            std::to_string(std::min(height, view.row + rows)) + "/" + std::to_string(height) +
            " · col. " + std::to_string(view.column + 1) + "–" +
            std::to_string(std::min(width, view.column + columns)) + "/" + std::to_string(width)) | ftxui::dim;
    }

    Element catalogBoards(bool =false) {
        if(!catalogPreview_.session())return ftxui::text("Sin vista previa válida.");
        return ui::allocatedElement([this](int width,int height) {
            const auto& game=catalogPreview_.session()->game();
            if(width<4 || height<5)return ftxui::text("Sin espacio; reduce datos o amplía la terminal.");
            const auto boardWidth=static_cast<std::size_t>(std::max(1,width-2));
            const auto boardHeight=static_cast<std::size_t>(std::max(1,height-2));
            auto geom=gameBoardGeometry(game,boardWidth,boardHeight,colorsEnabled());
            if(!geom.visible_rows || !geom.visible_cols)return ftxui::text("Sin espacio para el tablero.");
            catalogViewport_.clamp(game.height(),game.width(),geom.visible_rows,geom.visible_cols);
            geom.row_offset=catalogViewport_.row;
            geom.col_offset=catalogViewport_.column;
            return ftxui::vbox({heading("CURRENT · generación "+std::to_string(game.generation())),
                renderGameBoard(game,geom,colorsEnabled())|ftxui::flex,
                viewportLabel(catalogViewport_,game.height(),game.width(),geom.visible_rows,geom.visible_cols)});
        });
    }

    Element renderPatterns(std::size_t width,std::size_t,bool) {
        const bool roomy=ui::roomyTerminal(controls::terminalSize().columns,controls::terminalSize().rows);
        auto list=panel("CATÁLOGO DE PATRONES",ftxui::vbox({patternMenu_->Render()|ftxui::yframe|ftxui::flex,
            ftxui::separator(),patternActionsMenu_->Render()}));
        if(!roomy && !catalogDetail_)return list;
        std::vector<Element> metadata;
        if(const auto& entry=catalogPreview_.entry()) {
            metadata.push_back(ftxui::paragraph("Explorando: "+entry->name));
            metadata.push_back(ftxui::paragraph(entry->description));
            metadata.push_back(ftxui::text(std::to_string(entry->width)+" × "+std::to_string(entry->height)+(catalogPreview_.initial()?" · entrada inicial validada":" · entrada no válida")));
        }
        if(!catalogPreview_.error().empty())metadata.push_back(ftxui::paragraph(catalogPreview_.error()));
        const bool tiny=controls::terminalSize().rows<=20;
        std::string status=tiny?"Secuencial":"Vista previa: Secuencial";
        if(auto* session=catalogPreview_.session()) {
            status+=" · "+std::string(session->isRunning()?"Reproduciendo":"En pausa");
            if(!session->error().empty())metadata.push_back(ftxui::paragraph(session->error()));
        }
        auto body=ftxui::vbox({ftxui::paragraph(status),
            scrollDetail(std::move(metadata))|ftxui::size(ftxui::HEIGHT,ftxui::LESS_THAN,roomy?5:tiny?1:2),
            catalogBoards()|ftxui::flex});
        auto detail=tiny?body|ftxui::border:panel("FICHA · U Usar patrón",std::move(body));
        if(!roomy)return detail;
        return ftxui::hbox({list|ftxui::size(ftxui::WIDTH,ftxui::EQUAL,static_cast<int>(width/3)),ftxui::text(" "),detail|ftxui::flex});
    }

    Element renderHybridInput() {
        return panel("RECURSOS MPI + OpenMP",ftxui::vbox({
            ftxui::hbox({ftxui::text("Procesos MPI  "),hybridProcessesInput_->Render()|ftxui::flex}),
            ftxui::hbox({ftxui::text("Hilos por rank  "),hybridThreadsInput_->Render()|ftxui::flex}),
            ftxui::paragraph(hybridInputError_)|ftxui::color(ftxui::Color::Red)}));
    }

    Element renderEngines() {
        if(isDidacticEngineMenu()) return panel("MOTOR DIDÁCTICO",didacticEngineMenu_->Render()|ftxui::flex);
        return panel("MOTOR DE EJECUCIÓN",ftxui::vbox({ftxui::paragraph(state_.cudaInfo.diagnostic),engineMenu_->Render()|ftxui::flex}));
    }

    Element renderThreads() {
        if(state_.engine==Engine::Sequential)return panel("RECURSOS · SECUENCIAL",ftxui::vbox({
            ftxui::paragraph("1 hilo de cálculo; sin recursos configurables."),ftxui::text("Esc volver. Se conservan los ajustes OpenMP y MPI.")}));
        return panel("CONFIGURACIÓN OPENMP",
            ftxui::vbox({
                ftxui::text("Procesadores lógicos disponibles: " +
                            std::to_string(availableLogicalProcessors())),
                ftxui::text("Solicitados: " + std::to_string(state_.requestedThreads) +
                            "  ·  máximo permitido: " +
                            std::to_string(kMaxOpenMPThreads)),
                ftxui::text("El conteo lógico no representa núcleos físicos.") | ftxui::dim,
                threadMenu_->Render() | ftxui::flex,
            }));
    }

    Element renderInput(std::string title, const ftxui::Component& input, std::string hint) {
        return panel(std::move(title),
            ftxui::vbox({
                ftxui::text(std::move(hint)),
                input->Render() | ftxui::border,
                ftxui::text(state_.page==Page::PathInput?"Enter valida la ruta · Esc cancela":"Enter confirma · Esc cancela"),
            }));
    }

    void requestExit() {
        leaveCatalog();
        exitRequested_ = true;
        if(clusterSession_)clusterSession_->close();
        if(normalSession_)normalSession_->close();
        if(state_.didactic && !state_.didactic->closed()) state_.didactic->close();
        if (experiment().snapshot().active()) {
            exitWhenExperimentFinishes_ = true;
            state_.message = "Salida pendiente: se cerrará al finalizar el experimento.";
        } else if (catalogPreview_.drained() && (!clusterSession_ || !clusterSession_->snapshot().active()) &&
            (!normalSession_ || normalSession_->closed()) && (!state_.didactic || state_.didactic->closed())) screen_.Exit();
    }

    ClusterBenchmarkMemoryContext clusterBenchmarkMemory() const {
        const auto group = clusterSession_->snapshot();
        if (group.phase != ClusterPhase::Ready) return {};
        auto context = detail::clusterMemoryContext(group);
        context.uiBytes = retainedUiPayload();
        if (clusterBenchmark_) context.previousStudyBytes = clusterBenchmark_->retainedResultBytes();
        return context;
    }

    InputPreflight clusterPatternPreflight() const {
        if (!clusterBenchmarkMode_ || state_.returnAfterCatalog != Page::ComparisonConfig) return {};
        return [this](std::size_t width, std::size_t height) {
            detail::validateClusterPatternLoad(width, height, clusterBenchmarkMemory());
        };
    }

    std::size_t retainedUiPayload() const {
        using detail::checkedAdd;
        using detail::checkedMultiply;
        auto bytes = state_.input ? state_.input->cells.capacity() : 0;
        auto gameBytes = [&](const Game& game) {
            return checkedMultiply(2, checkedMultiply(checkedAdd(game.width(), 2), checkedAdd(game.height(), 2)));
        };
        if(normalSession_) {
            bytes=checkedAdd(bytes,checkedAdd(normalSession_->retainedInputBytes(),gameBytes(normalSession_->game())));
            if(normalSession_->preview())bytes=checkedAdd(bytes,gameBytes(*normalSession_->preview()));
        }
        if (clusterBenchmarkMode_) {
            bytes = checkedAdd(bytes, catalogPreview_.retainedPayload());
            if (experiment_) bytes = checkedAdd(bytes, experiment_->retainedResultBytes());
        } else {
            if(catalogPreview_.initial())bytes=checkedAdd(bytes,catalogPreview_.initial()->cells.capacity());
            if(catalogPreview_.session())bytes=checkedAdd(bytes,gameBytes(catalogPreview_.session()->game()));
        }
        if (state_.didactic) {
            bytes = checkedAdd(bytes, state_.didactic->initialInput().cells.capacity());
            for (const auto* game : {state_.didactic->preStep(), state_.didactic->postStep()})
                if (game) bytes = checkedAdd(bytes, gameBytes(*game));
            if (const auto* trace = state_.didactic->stepTrace())
                bytes = checkedAdd(bytes, checkedMultiply(trace->workers.capacity(), sizeof(core::WorkerRecord)));
        }
        if (state_.benchmark)
            bytes = checkedAdd(bytes, checkedMultiply(state_.benchmark->samples.capacity(), sizeof(BenchmarkSample)));
        return bytes;
    }

    ExperimentExecution& experiment() const {
        return *(clusterBenchmarkMode_ ? clusterBenchmark_ : experiment_);
    }

    void returnToCluster() {
        clusterBenchmarkMode_ = false;
        cancelClusterBenchmark_ = false;
        clusterCancelAsking_ = false;
        clusterTicker_.request_stop();
        completionPendingId_ = 0;
        state_.page = Page::Cluster;
        clusterBenchmarkButton_->TakeFocus();
    }

    void exportClusterBenchmark() {
        const auto snapshot = experiment().snapshot();
        if (snapshot.phase != ExecutionPhase::Finished || !snapshot.latest) return;
        try {
            const auto stamp = std::chrono::system_clock::now().time_since_epoch();
            const auto name = "benchmark-cluster-" +
                std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(stamp).count()) +
                "-" + std::to_string(snapshot.description.id);
            const auto& result = std::get<ExperimentResult>(snapshot.latest->result);
            const auto paths = exportExperimentCsv(result, snapshot.latest->context, std::filesystem::current_path() / name);
            const auto folder = paths.samples.parent_path();
            clusterExportMessage_ = "CSV guardados en " + folder.string() +
                (paths.ranks.empty() ? "" : " (con ranks.csv: tiempos por nodo)");
            // The session log lives in bench-diag/; a copy keeps it with the CSV.
            if (result.study && !result.study->diagnosticsLog.empty()) {
                std::error_code error;
                std::filesystem::copy_file(result.study->diagnosticsLog, folder / "diagnostico-sesion.log", error);
                if (!error) clusterExportMessage_ += " y diagnostico-sesion.log";
            }
        } catch (const std::exception& error) {
            clusterExportMessage_ = "Error al exportar CSV. " + std::string(error.what());
        }
        resultRow_ = 0;
    }

    std::string launchExperiment(bool scaling, ExperimentFormConfig config) {
        if(!catalogPreview_.drained())return "Espera al cierre de la vista previa antes de medir.";
        if (clusterBenchmarkMode_ && clusterSession_->snapshot().phase != ClusterPhase::Ready)
            return "El grupo MPI ya no está disponible.";
        if(state_.didactic && state_.didactic->ownsMPISession()) return "Espera al cierre de la sesión didáctica MPI antes de medir.";
        if (experiment().snapshot().active()) return "Ya hay un experimento activo. Consulta Resultados de la sesión.";
        if (exitWhenExperimentFinishes_) return "La aplicación está pendiente de cierre.";
        if (state_.benchmarkRunning || (state_.didactic && state_.didactic->busy()))
            return "Espera a que termine la preparación o medición activa.";
        if(normalSession_) {
            normalSession_->pause();playbackTimer_.request_stop();
            if(normalSession_->busy())return "Espera al cierre o cálculo de la simulación normal.";
            if(normalSession_->engine()==Engine::MPI && !normalSession_->closed()) {normalSession_->close();return "Espera al cierre de la simulación MPI antes de medir.";}
            if(!normalSession_->releaseCudaResources())return "No se pudo confirmar la liberación de recursos CUDA; reinicia la aplicación antes de medir.";
        }
        try {
            const auto bytes = retainedUiPayload();
            if (clusterBenchmarkMode_) {
                cancelClusterBenchmark_ = false;
                clusterCancelAsking_ = false;
                clusterLive_.reset();
                startClusterTicker();
                clusterExportMessage_.clear();
                comparisonTab_ = 0;
                resultRow_ = 0;
                completionDisplayedId_ = 0;
            }
            if (!experiment().start(scaling, std::move(config), state_.input ? &*state_.input : nullptr,
                                    std::filesystem::path(state_.path).filename().string(), bytes))
                return "Ya hay un experimento activo.";
            resultRow_ = 0; comparisonTab_=0; scalingTab_=0; comparisonSampleDetails_=false; comparisonMethodDetails_=false; scalingSampleDetails_=false; scalingMethodDetails_=false;
            benchmarkCompletionTimer_.request_stop();
            completionPendingId_=experiment().snapshot().description.id;
            completionDisplayedId_=0;completionUntil_={};
            state_.page = Page::ExperimentExecution;
            return {};
        } catch (const std::exception& error) { return error.what(); }
    }

    bool showingComparison() const {
        const auto snapshot = experiment().snapshot();
        return snapshot.latest && std::holds_alternative<ExperimentResult>(snapshot.latest->result)
            && (state_.page == Page::BenchmarkResults || snapshot.phase == ExecutionPhase::Finished ||
                (snapshot.phase == ExecutionPhase::Error && snapshot.latest->description.id == snapshot.description.id));
    }

    bool showingComparisonSamples() const {
        if (!showingComparison() || static_cast<ComparisonTab>(comparisonTab_) != ComparisonTab::Samples) return false;
        const auto snapshot = experiment().snapshot();
        return std::get<ExperimentResult>(snapshot.latest->result).study.has_value();
    }

    bool showingComparisonMethod() const {
        if (!showingComparison() || static_cast<ComparisonTab>(comparisonTab_) != ComparisonTab::Method) return false;
        const auto snapshot = experiment().snapshot();
        return std::get<ExperimentResult>(snapshot.latest->result).study.has_value();
    }

    bool showingScaling() const {
        const auto snapshot = experiment().snapshot();
        return snapshot.latest && std::holds_alternative<ScalingResult>(snapshot.latest->result)
            && (state_.page == Page::BenchmarkResults || snapshot.phase == ExecutionPhase::Finished ||
                (snapshot.phase == ExecutionPhase::Error && snapshot.latest->description.id == snapshot.description.id));
    }

    bool showingScalingSamples() const {
        return showingScaling() && static_cast<ScalingTab>(scalingTab_)==ScalingTab::Samples;
    }

    bool showingScalingMethod() const {
        return showingScaling() && static_cast<ScalingTab>(scalingTab_)==ScalingTab::Method;
    }

    // Resolve paragraph heights at the viewport width before yframe computes
    // the selected row's position. Otherwise wrapped paragraphs report stale
    // heights and the frame can keep showing the first screen.
    Element resultViewport(std::vector<Element> rows, Element tabs) {
        const int width = std::max(1, static_cast<int>(controls::terminalSize().columns) - 3);
        for(auto& row:rows)row=fitResultRow(std::move(row),width);
        resultRows_ = static_cast<int>(rows.size());
        resultRow_ = std::clamp(resultRow_, 0, std::max(0, resultRows_ - 1));
        if (!rows.empty()) rows[resultRow_] = rows[resultRow_] | ftxui::focus;
        return ftxui::vbox({std::move(tabs), ftxui::separator(),
            ftxui::vbox(std::move(rows)) | ftxui::vscroll_indicator | ftxui::yframe | ftxui::flex,
            ftxui::text("Bloque " + std::to_string(resultRow_ + 1) + "/" + std::to_string(resultRows_) +
                " · ↑↓ desplazar · Inicio/Fin") | ftxui::dim});
    }

    Element renderScaling(const ExecutionSnapshot& snapshot, bool session) {
        const auto& stored = *snapshot.latest;
        const auto& scaling = std::get<ScalingResult>(stored.result);
        std::vector<Element> rows;
        if (snapshot.phase != ExecutionPhase::Finished) {
            const char* status = snapshot.phase == ExecutionPhase::Error ? "Error" :
                snapshot.phase == ExecutionPhase::Preparing ? "Preparando entrada" : "Ejecutando mediciones";
            rows.push_back(ftxui::paragraph(std::string("Estado: ") + status +
                " · ejecución actual #" + std::to_string(snapshot.description.id)));
            if (!snapshot.error.empty()) rows.push_back(ftxui::paragraph(snapshot.error) | ftxui::color(ftxui::Color::Red));
            rows.push_back(ftxui::text("Resultado conservado · ejecución #" + std::to_string(stored.description.id)));
        }
        auto presentation = scalingRows(scaling, stored.description.patternName,
            static_cast<ScalingTab>(scalingTab_), static_cast<int>(controls::terminalSize().columns) - 2,
            identityCyan(), ftxui::Color::RGB(98,232,137), scalingSampleDetails_, scalingMethodDetails_);
        auto tabs = presentation.front();
        rows.insert(rows.end(), std::make_move_iterator(presentation.begin() + 1), std::make_move_iterator(presentation.end()));
        rows.push_back(ftxui::text(" "));
        rows.push_back(ftxui::text("Ejecución #" + std::to_string(stored.description.id)) | ftxui::dim);
        return panel(session ? "RESULTADOS DE LA SESIÓN" :
            std::get<ScalingResult>(stored.result).config.parallelEngine==Engine::CUDA?"BLOQUES CUDA":std::get<ScalingResult>(stored.result).config.parallelEngine==Engine::MPI?"ESCALABILIDAD MPI":"ESCALABILIDAD OPENMP",
            resultViewport(std::move(rows), std::move(tabs)));
    }

    Element renderComparison(const ExecutionSnapshot& snapshot, bool session) {
        const auto& stored = *snapshot.latest;
        const auto& comparison = std::get<ExperimentResult>(stored.result);
        std::vector<Element> rows;
        if (snapshot.phase != ExecutionPhase::Finished) {
            const char* status = snapshot.phase == ExecutionPhase::Error ? "Error" :
                snapshot.phase == ExecutionPhase::Preparing ? "Preparando entrada" : "Ejecutando mediciones";
            rows.push_back(ftxui::paragraph(std::string("Estado: ") + status +
                " · ejecución actual #" + std::to_string(snapshot.description.id)));
            if (!snapshot.error.empty()) rows.push_back(ftxui::paragraph(snapshot.error) | ftxui::color(ftxui::Color::Red));
        } else if (!comparison.study)
            rows.push_back(ftxui::text("Estado: Finalizado · Ejecución #" + std::to_string(stored.description.id)) |
                ftxui::color(ftxui::Color::RGB(98,232,137)));
        if (snapshot.phase != ExecutionPhase::Finished)
            rows.push_back(ftxui::text("Resultado conservado · ejecución #" + std::to_string(stored.description.id)));
        if (clusterBenchmarkMode_ && !clusterExportMessage_.empty())
            rows.push_back(ftxui::paragraph(clusterExportMessage_));
        auto presentation = comparisonRows(comparison, stored.description.patternName,
            static_cast<ComparisonTab>(comparisonTab_), static_cast<int>(controls::terminalSize().columns) - 2,
            identityCyan(), ftxui::Color::RGB(98,232,137), comparisonSampleDetails_, comparisonMethodDetails_);
        auto tabs = presentation.front();
        rows.insert(rows.end(), std::make_move_iterator(presentation.begin() + 1), std::make_move_iterator(presentation.end()));
        if (comparison.study) {
            rows.push_back(ftxui::text(" "));
            rows.push_back(ftxui::text("Ejecución #" + std::to_string(stored.description.id)) | ftxui::dim);
        }
        return panel(session ? "RESULTADOS DE LA SESIÓN" : clusterBenchmarkMode_ ? "BENCHMARK DEL CLÚSTER" : "COMPARACIÓN DE MOTORES",
            resultViewport(std::move(rows), std::move(tabs)));
    }

    bool showExperimentCompletion(const ExecutionSnapshot& snapshot) {
        if(snapshot.phase!=ExecutionPhase::Finished || !snapshot.latest ||
           snapshot.latest->description.id!=snapshot.description.id || completionPendingId_!=snapshot.description.id) return false;
        const bool valid=std::visit([](const auto& data) {
            if(data.study) return data.study->complete && data.study->cleanupConfirmed &&
                !data.study->summaries.empty() && std::all_of(data.study->summaries.begin(),data.study->summaries.end(),
                    [](const auto& summary){return summary.valid && summary.equivalent;});
            return data.summary.validForComparison && data.summary.equivalent;
        },snapshot.latest->result);
        if(!valid) {completionPendingId_=0;return false;}
        const auto now=std::chrono::steady_clock::now();
        if(completionDisplayedId_!=snapshot.description.id) {
            completionDisplayedId_=snapshot.description.id;
            // Long cluster runs: a bell tells the room it is done (CONWAY_BELL=0 silences it).
            if(clusterBenchmarkMode_ && ui::theme::bellEnabled()) {
                [[maybe_unused]] const auto written = ::write(STDOUT_FILENO, "\a", 1);
            }
            completionUntil_=now+400ms;
            benchmarkCompletionTimer_.request_stop();
            benchmarkCompletionTimer_=std::jthread([this](std::stop_token token) {
                std::mutex mutex;std::condition_variable_any wake;std::unique_lock lock(mutex);
                wake.wait_for(lock,token,400ms,[]{return false;});
                if(!token.stop_requested()) screen_.PostEvent(Event::Custom);
            });
        }
        if(now<completionUntil_) return true;
        completionPendingId_=0;
        return false;
    }

    // Refreshes the cluster run screen twice a second (elapsed time, estimates,
    // node progress) until the run ends; data arriving also refreshes it.
    void startClusterTicker() {
        clusterTicker_.request_stop();
        clusterTicker_ = std::jthread([this](std::stop_token token) {
            std::mutex mutex;
            std::condition_variable_any wake;
            std::unique_lock lock(mutex);
            while (!wake.wait_for(lock, token, 500ms, [] { return false; }) && !token.stop_requested()) {
                if (clusterLive_.snapshot().ended != LiveClock::time_point{}) break;
                screen_.PostEvent(Event::Custom);
            }
        });
    }

    Element renderClusterRunScreen(const ExecutionSnapshot& snapshot) {
        const auto group = clusterSession_->snapshot();
        ClusterRunInput input;
        input.live = clusterLive_.snapshot();
        input.progress = group.progress;
        input.members.assign(group.members.size(), {});
        for (const auto& member : group.members)
            if (member.rank && *member.rank >= 0 && static_cast<std::size_t>(*member.rank) < input.members.size())
                input.members[static_cast<std::size_t>(*member.rank)] = member;
        input.now = LiveClock::now();
        input.cancel = cancelClusterBenchmark_ ? ClusterRunInput::Cancel::Waiting :
            clusterCancelAsking_ ? ClusterRunInput::Cancel::Asking : ClusterRunInput::Cancel::None;
        if (group.phase == ClusterPhase::Error || group.phase == ClusterPhase::Lobby)
            input.groupError = group.message.empty() ? "un cliente se desconectó." : group.message;
        else if (group.phase == ClusterPhase::Closing) input.groupError = "cerrando la sesión MPI.";
        input.preparing = snapshot.phase == ExecutionPhase::Preparing;
        input.progressEnabled = liveProgressEnabled();
        input.attemptsDone = snapshot.completedWork;
        input.attemptsTotal = snapshot.totalWork;
        const auto terminal = controls::terminalSize();
        const auto layout = ui::theme::layoutFor(terminal.columns, terminal.rows);
        const auto theme = ui::theme::current();
        resultRows_ = 1; resultRow_ = 0;
        auto body = ftxui::Make<ui::AllocatedElement>([input, layout, theme](int width, int height) {
            return renderClusterRun(input, layout, width, height, theme);
        });
        return panel("BENCHMARK DEL CLÚSTER", std::move(body));
    }

    Element renderExperimentProgress(const ExecutionSnapshot& snapshot, bool session) {
        using namespace ftxui;
        if (clusterBenchmarkMode_ && !session && (clusterLive_.snapshot().running || clusterLive_.snapshot().finished))
            return renderClusterRunScreen(snapshot);
        const auto terminal=controls::terminalSize();
        const auto& d=snapshot.description;
        const auto& sc=d.config.scaling;
        const bool finished=snapshot.phase==ExecutionPhase::Finished;
        const int percent=finished?100:snapshot.totalWork?
            std::clamp(static_cast<int>(static_cast<long double>(snapshot.completedWork)*100/snapshot.totalWork),0,99):0;
        const auto tint=finished?Color::RGB(98,232,137):identityCyan();
        const int barWidth=std::clamp(static_cast<int>(terminal.columns)-24,12,48);
        const std::string title=clusterBenchmarkMode_?"BENCHMARK DEL CLÚSTER":!d.scaling?"COMPARACIÓN DE MOTORES":
            sc.parallelEngine==Engine::CUDA?"BLOQUES CUDA":sc.parallelEngine==Engine::MPI?"ESCALABILIDAD MPI":"ESCALABILIDAD OPENMP";
        const std::string status=clusterBenchmarkMode_ && cancelClusterBenchmark_ ? "Esperando el intento en curso" :
            finished?"Benchmark completado":
            snapshot.phase==ExecutionPhase::Preparing?"Preparando entrada":"Ejecutando benchmark";
        const auto digits=std::to_string(percent);
        auto progress=hbox({gauge(static_cast<float>(percent)/100)|color(tint)|
            bgcolor(Color::RGB(35,40,44))|size(WIDTH,EQUAL,barWidth),
            text("  "+std::string(3-digits.size(),' ')+digits+" %")|bold|color(tint)});
        auto card=vbox({text(" "),text(status)|bold|color(tint),text(" "),std::move(progress),text(" ")});
        if (clusterBenchmarkMode_) {
            if (snapshot.totalWork)
                card = vbox({std::move(card), text(std::to_string(snapshot.completedWork) + "/" +
                    std::to_string(snapshot.totalWork) + " intentos") | center});
            const auto group = clusterSession_->snapshot();
            if (group.phase == ClusterPhase::Error || group.phase == ClusterPhase::Lobby)
                card = vbox({std::move(card), paragraph("Grupo MPI perdido durante Benchmark. " + group.message) |
                    color(Color::Red) | size(WIDTH, LESS_THAN, barWidth)});
            if (group.phase == ClusterPhase::Closing)
                card = vbox({std::move(card), text("Cerrando sesión MPI") | center});
        }
        card=hbox({text("  "),std::move(card),text("  ")})|border;
        resultRows_=1;resultRow_=0;
        return panel(session?"RESULTADOS DE LA SESIÓN":title,card|center);
    }

    Element renderExperiment(bool session) {
        const auto snapshot = experiment().snapshot();
        if(showExperimentCompletion(snapshot)) return renderExperimentProgress(snapshot,session);
        if (snapshot.latest && std::holds_alternative<ExperimentResult>(snapshot.latest->result)
            && (session || snapshot.phase == ExecutionPhase::Finished ||
                (snapshot.phase == ExecutionPhase::Error && snapshot.latest->description.id == snapshot.description.id))) return renderComparison(snapshot, session);
        if (snapshot.latest && std::holds_alternative<ScalingResult>(snapshot.latest->result)
            && (session || snapshot.phase == ExecutionPhase::Finished ||
                (snapshot.phase == ExecutionPhase::Error && snapshot.latest->description.id == snapshot.description.id))) return renderScaling(snapshot, session);
        if (snapshot.active()) return renderExperimentProgress(snapshot, session);
        const auto& d = snapshot.description;
        std::vector<Element> rows;
        const char* status = "Listo";
        switch (snapshot.phase) {
            case ExecutionPhase::Ready: break;
            case ExecutionPhase::Preparing: status = "Preparando entrada"; break;
            case ExecutionPhase::Running: status = "Ejecutando mediciones"; break;
            case ExecutionPhase::Finished: status = "Finalizado"; break;
            case ExecutionPhase::Error: status = "Error"; break;
        }
        rows.push_back(ftxui::text(std::string("Estado: ") + status) |
            ftxui::color(snapshot.phase == ExecutionPhase::Finished
                ? ftxui::Color::RGB(98, 232, 137) : identityCyan()));
        if (d.id) {
            rows.push_back(ftxui::text("Ejecución #" + std::to_string(d.id) + " · " +
                (d.scaling ? (d.config.scaling.parallelEngine==Engine::CUDA?"Bloques CUDA":d.config.scaling.parallelEngine==Engine::MPI?"Escalabilidad MPI":"Escalabilidad OpenMP") : "Comparación de motores")));
            rows.push_back(ftxui::paragraph("Entrada: " + (d.config.generated ? std::string("Tablero generado") : d.patternName) +
                " · " + std::to_string(d.width) + " × " + std::to_string(d.height) + " (ancho × alto)"));
            const auto& c = d.config.comparison;
            const auto& sc = d.config.scaling;
            rows.push_back(ftxui::paragraph("Generaciones: " + std::to_string(d.scaling ? sc.generations : c.generations) +
                " · Calentamientos: " + std::to_string(d.scaling ? sc.warmups : c.warmups) +
                " · Repeticiones: " + std::to_string(d.scaling ? sc.repetitions : c.repetitions)));
            std::string resources;
            if(d.scaling) {
                if(sc.parallelEngine==Engine::CUDA) {
                    resources="Bloques CUDA: ";for(auto block:sc.cudaBlocks)resources+=std::to_string(block.x)+"x"+std::to_string(block.y)+" ";
                } else {
                resources=sc.parallelEngine==Engine::MPI?"Procesos solicitados: ":"Hilos solicitados: ";
                for(auto p:sc.parallelEngine==Engine::MPI?sc.requestedProcesses:sc.requestedThreads) resources+=std::to_string(p)+" ";
                }
            } else {
                resources="Participantes: ";
                for(const auto& participant:c.participants) resources+=configurationName(participant,clusterBenchmarkMode_)+" ";
            }
            rows.push_back(ftxui::paragraph(resources));
        }
        if (!snapshot.error.empty()) {
            if (clusterBenchmarkMode_) {
                // Same visual language as the run screen: icon + text, diagnosis next to the error.
                const auto look = ui::theme::current();
                // Headline and diagnosis first: the detail can be long (process output).
                const bool lost = snapshot.error.find("Grupo MPI perdido") != std::string::npos;
                rows.push_back(ftxui::paragraph(ui::theme::icon(ui::theme::Status::Error, look) +
                    (lost ? " Benchmark interrumpido: Grupo MPI perdido. La app sigue abierta; Esc vuelve a la sesión."
                          : " Benchmark interrumpido por un error.")) | ui::theme::style(ui::theme::Tone::Error, look));
                rows.push_back(ftxui::paragraph("Diagnóstico en el cliente afectado: ss -tni · python3 "
                    "scripts/cluster/cluster.py netcheck <IP del servidor> · registro de la sesión en "
                    "~/.config/conway/runtime/bench-diag/") | ui::theme::style(ui::theme::Tone::Warning, look));
                rows.push_back(ftxui::paragraph(snapshot.error) | ui::theme::style(ui::theme::Tone::Error, look));
            } else rows.push_back(ftxui::paragraph(snapshot.error) | ftxui::color(ftxui::Color::Red));
        }
        if (snapshot.latest && (session || snapshot.phase == ExecutionPhase::Finished)) {
            const auto& stored = *snapshot.latest;
            rows.push_back(ftxui::separator());
            rows.push_back(ftxui::text("Resultado conservado · ejecución #" + std::to_string(stored.description.id)));
            auto number = [](double value) { std::ostringstream out; out << std::setprecision(8) << value; return out.str(); };
            auto summary = [&](std::string label, const ExperimentSummary& data) {
                rows.push_back(ftxui::text(std::move(label)));
                rows.push_back(ftxui::text(std::string("Equivalencia: ") + (data.equivalent ? "SI" : "NO") +
                    " · Validez: " + (data.validForComparison ? "SI" : "NO")));
                if (data.sequentialStatistics) rows.push_back(ftxui::text("Mediana secuencial: " + number(data.sequentialStatistics->medianMs) + " ms"));
                if (data.openMPStatistics) rows.push_back(ftxui::text("Mediana OpenMP: " + number(data.openMPStatistics->medianMs) + " ms"));
                rows.push_back(ftxui::text("Speedup: " + (data.speedup ? number(*data.speedup) : "N/D") +
                    " · Eficiencia: " + (data.efficiency ? number(*data.efficiency) : "N/D")));
            };
            std::visit([&](const auto& result) {
                if constexpr (std::is_same_v<std::decay_t<decltype(result)>, ExperimentResult>) summary("Comparación de motores", result.summary);
                else for (const auto& point : result.summary.points)
                    summary("OpenMP · " + std::to_string(point.requestedThreads) + " hilos solicitados", point.summary);
            }, stored.result);
            rows.push_back(ftxui::text("Contexto conservado: " + stored.context.studyId) | ftxui::dim);
        }
        resultRows_ = static_cast<int>(rows.size());
        resultRow_ = std::clamp(resultRow_, 0, std::max(0, resultRows_ - 1));
        if (!rows.empty()) rows[static_cast<std::size_t>(resultRow_)] =
            rows[static_cast<std::size_t>(resultRow_)] | ftxui::focus;
        return panel(session ? "RESULTADOS DE LA SESIÓN · ÚLTIMO EXPERIMENTO" : "EXPERIMENTO",
                     ftxui::vbox(std::move(rows)) | ftxui::yframe | ftxui::flex);
    }

    Element renderBenchmarkMenu() {
        static const std::array<const char*, 3> descriptions{
            "Compara los motores con la misma entrada.",
            "Varía hilos, procesos o tamaños de bloque CUDA.",
            "Consulta el estado y el último resultado.",
        };
        return panel("BENCHMARK", ftxui::vbox({
            benchmarkMenu_->Render(),
            ftxui::separator(),
            ftxui::paragraph(descriptions.at(
                static_cast<std::size_t>(state_.benchmarkSelection))) | ftxui::dim,
        }));
    }

    Element renderBenchmark() {
        if (state_.benchmarkRunning) {
            return panel("BENCHMARK · Secuencial vs OpenMP",
                ftxui::vbox({
                    ftxui::text(activePattern(state_)),
                    ftxui::text("20 generaciones · 5 repeticiones · " +
                                std::to_string(state_.requestedThreads) +
                                " hilos OpenMP solicitados"),
                    ftxui::text("Ejecutando mediciones…") |
                        ftxui::color(ftxui::Color::Yellow),
                }));
        }
        if (!state_.benchmark) {
            return panel("BENCHMARK",
                ftxui::text("No hay resultados. Pulsa Esc para volver."));
        }
        std::vector<Element> reportRows;
        std::istringstream report(benchmarkReport(*state_.benchmark));
        std::string line;
        while (std::getline(report, line)) {
            reportRows.push_back(ftxui::text(std::move(line)));
        }
        if (state_.input && state_.input->cells.size() < 256) {
            reportRows.push_back(
                ftxui::text("Nota: tablero pequeño; el overhead OpenMP puede dominar.") |
                ftxui::color(ftxui::Color::Yellow));
        }
        reportRows.push_back(
            ftxui::text("Pulsa Esc para volver.") | ftxui::dim);
        return panel("BENCHMARK · " + activePattern(state_),
            ftxui::vbox(std::move(reportRows)));
    }

    // Render del modo didactico. Esta vista NO recalcula reglas de
    // Conway; solo muestra la StepTrace capturada por el worker y
    // la revelacion progresiva basada en el reloj de reproduccion.
    bool handleHybridSelection(Event event) {
        if(!state_.didactic->isHybrid() || mpiDidacticView_!=0) return false;
        const auto capture=state_.didactic->capture();
        if(!capture || !capture->mpiTrace) return false;
        const auto& trace=*capture->mpiTrace;
        if(event==Event::Return) {
            mpiDidacticView_=1;
            mpiDidacticRow_=0;
        } else if(event==Event::ArrowUp) {
            if(mpiSelectedRow_>0) --mpiSelectedRow_;
        } else if(event==Event::ArrowDown) {
            mpiSelectedRow_=std::min(mpiSelectedRow_+1,trace.height-1);
        } else return false;
        for(const auto& rank:trace.ranks) {
            const auto& p=rank.partition;
            if(p.firstRow<=mpiSelectedRow_ && mpiSelectedRow_<p.endRow()) {
                mpiDidacticRank_=p.rank;
                break;
            }
        }
        mpiFollowRow_=true;
        return true;
    }

    didactic_view::Blocks mpiLocalBlocks(const mpi::MpiStepTrace& trace,DidacticStage stage,
                                         std::optional<std::size_t> selected) const {
        auto summary=didactic_view::summary(trace,mpiDidacticRank_,stage);
        auto boards=didactic_view::local(trace,mpiDidacticRank_,stage,false,selected);
        if(selected) {
            const auto& rank=trace.ranks[mpiDidacticRank_];
            if(stage==DidacticStage::MPIThreadWork && rank.team) {
                const auto& team=*rank.team;
                boards.insert(boards.begin(),{std::to_string(team.requested)+" solicitados · "+
                    std::to_string(team.effective)+" efectivos · "+
                    std::to_string(team.workers.size())+" con trabajo",{}});
            }
            boards.insert(boards.end(),summary.begin(),summary.end());
            return boards;
        }
        summary.insert(summary.end(),boards.begin(),boards.end());
        return summary;
    }

    std::vector<Element> mpiDidacticRows(const didactic_view::Blocks& blocks,int width,int columnOffset=-1,int* selectedLine=nullptr) {
        std::vector<Element> rows;
        const bool colors=colorsEnabled();
        auto appendText=[&](const std::string& line) {
            std::string row;int cells=0;
            for(std::size_t offset=0;offset<line.size();) {
                std::size_t end=offset+1;
                while(end<line.size() && (static_cast<unsigned char>(line[end])&0xc0)==0x80)++end;
                const auto glyph=line.substr(offset,end-offset);const int size=ftxui::string_width(glyph);
                if(glyph=="\n") {rows.push_back(ftxui::text(row));row.clear();cells=0;offset=end;continue;}
                if(cells+size>width && !row.empty()) {
                    const auto space=row.rfind(' ');
                    if(space!=std::string::npos && space>row.size()/2) {
                        rows.push_back(ftxui::text(row.substr(0,space)));row=row.substr(space+1);cells=ftxui::string_width(row);
                    } else {rows.push_back(ftxui::text(row));row.clear();cells=0;}
                }
                row+=glyph;cells+=size;offset=end;
            }
            rows.push_back(ftxui::text(row));
        };
        for(const auto& block:blocks) {
            const auto firstRow=rows.size();
            appendText(block.text);
            if(block.heading)for(auto i=firstRow;i<rows.size();++i) {
                rows[i]=rows[i]|ftxui::bold;
                if(colors)rows[i]=rows[i]|ftxui::color(ftxui::Color::RGB(83,191,208));
            }
            if(!block.grid)continue;
            const auto& g=*block.grid;
            // Same grid borders, geometry and cells as local didactic boards.
            // All physical rows remain scrollable; only columns use a viewport.
            int longestLabel=0;
            for(const auto& label:g.labels) longestLabel=std::max(longestLabel,ftxui::string_width(label));
            const int labelWidth=std::clamp(longestLabel+3,6,std::min(16,std::max(6,width/3)));
            const auto geometry=ui::computeBoardGeometry(std::max(0,width-labelWidth),g.height*2+1,g.width,g.height,2);
            if(!geometry.visible_cols) {appendText("Sin espacio para la cuadrícula.");continue;}
            const auto count=geometry.visible_cols;
            const auto offset=std::min(static_cast<std::size_t>(columnOffset < 0 ? mpiDidacticCol_ : columnOffset),g.width-count);
            if(count<g.width)appendText("Columnas "+std::to_string(offset)+"-"+std::to_string(offset+count-1)+"/"+std::to_string(g.width)+" · ←→ mover");
            auto border=[&](const char* middle,const char* left,const char* right) {
                rows.push_back(ftxui::hbox({ftxui::text(std::string(labelWidth,' ')),gridElement(gridBorder(count,middle,left,right,geometry.cell_chars),colors)})|ftxui::hcenter);
            };
            border("┬","┌","┐");
            for(std::size_t y=0;y<g.height;++y) {
                const auto label=y<g.labels.size()?g.labels[y]:std::string{};
                // Explicit RGB text remains readable across terminal palettes.
                const bool longLabel=ftxui::string_width(label)>labelWidth-3;
                if(longLabel) appendText(label);
                const int owner=g.owners[y*g.width+offset];
                const bool selected=g.selectedRow==y;
                auto stripe=ftxui::text(selected?"> ":colors?"▌ ":"  ");
                auto labelText=ftxui::text(longLabel?(g.rowKinds[y]?"HALO":"FILA"):label)|ftxui::bold;
                if(colors) {
                    stripe=stripe|ftxui::color(owner>=0?workerColor(owner):ftxui::Color::RGB(150,160,170));
                    labelText=labelText|ftxui::color(ftxui::Color::RGB(238,242,248));
                }
                auto band=ftxui::hbox({std::move(stripe),std::move(labelText)})|ftxui::size(ftxui::WIDTH,ftxui::EQUAL,labelWidth);
                if(colors) band=band|ftxui::bgcolor(ftxui::Color::RGB(22,27,34));
                auto edge=[&](std::size_t x) {
                    int emphasis=0;
                    if(x>offset)emphasis=std::max(emphasis,static_cast<int>(g.emphasis[y*g.width+x-1]));
                    if(x<offset+count)emphasis=std::max(emphasis,static_cast<int>(g.emphasis[y*g.width+x]));
                    const auto kind=g.rowKinds[y];
                    auto line=gridElement(emphasis==2?"║":emphasis==1?"┃":kind==1?"┆":kind==2?"╎":"│",colors);
                    if(emphasis) {line=line|ftxui::bold;if(colors)line=line|ftxui::color(ftxui::Color::Yellow);}
                    return line;
                };
                std::vector<Element> cells{std::move(band),edge(offset)};
                for(std::size_t x=offset;x<offset+count;++x) {
                    const auto i=y*g.width+x;
                    if(g.compactSymbols && !colors) {
                        std::string symbol(1,!g.known[i]?'?':g.values[i]?'O':'.');
                        symbol.resize(geometry.cell_chars,' ');
                        cells.push_back(ftxui::text(symbol));
                    } else cells.push_back(didacticCellElement(g.values[i]!=0,g.known[i]!=0,
                        static_cast<std::int8_t>(g.owners[i]),geometry.cell_chars,colors));
                    cells.push_back(edge(x+1));
                }
                if(selected && selectedLine) *selectedLine=static_cast<int>(rows.size());
                rows.push_back(ftxui::hbox(std::move(cells))|ftxui::hcenter);
                if(y+1==g.height)border("┴","└","┘");else border("┼","├","┤");
            }
        }
        return rows;
    }

    Element renderMPIError(const DidacticFrame& frame) {
        const auto error=frame.error_message;
        // Only classify explicit resource diagnostics; preserve all other failures
        // without guessing their cause. PMIx warnings remain in technical details.
        const bool cpuUnavailable=error.find("more cpus than are available")!=std::string::npos ||
            error.find("not enough slots")!=std::string::npos ||
            error.find("insufficient slots")!=std::string::npos;
        const auto title=cpuUnavailable
            ? "No se pudo iniciar MPI con "+std::to_string(frame.requested_processes)+" procesos"
            : "No se pudo completar la captura MPI";
        auto content=ui::allocatedElement([this,error,cpuUnavailable,title](int width,int height) {
            didactic_view::Blocks blocks{
                {title,{}},{"",{}},
                {cpuUnavailable
                    ? "La configuración actual de MPI no permite asignar los procesos solicitados a las CPU disponibles."
                    : "La sesión MPI se detuvo y no se pudo completar la visualización didáctica.",{}},
                {"",{}},{"Qué puedes hacer",{}},{"",{}},
                {cpuUnavailable
                    ? "1. Pulsa Esc para volver al menú y abre la configuración de procesos MPI."
                    : "1. Pulsa Esc para volver al menú y revisa la configuración de MPI.",{}},
                {"",{}},{cpuUnavailable
                    ? "2. Selecciona menos procesos; puedes empezar con 2 o 4."
                    : "2. Abre los detalles técnicos con D para consultar la causa del fallo.",{}},
                {"",{}},{"3. Vuelve a abrir la visualización didáctica para reintentar.",{}},
                {"",{}},{mpiErrorDetails_ ? "D: ocultar detalles técnicos" : "D: ver detalles técnicos",{}}};
            if(mpiErrorDetails_) {
                blocks.push_back({"",{}});
                blocks.push_back({"Detalles técnicos de MPI",{}});
                blocks.push_back({"",{}});
                blocks.push_back({error,{}});
            }
            auto lines=mpiDidacticRows(blocks,std::max(1,width-2));
            // Color supports the hierarchy; headings remain clear without color.
            const ftxui::Color color=colorsEnabled()?ftxui::Color(ftxui::Color::Red):ftxui::Color(ftxui::Color::Default);
            const auto titleRows=mpiDidacticRows({{title,{}}},std::max(1,width-2)).size();
            for(std::size_t i=0;i<titleRows;++i)
                lines[i]=lines[i]|ftxui::bold|ftxui::color(color);
            const int visible=std::max(1,height-1);
            mpiDidacticMaxOffset_=std::max(0,static_cast<int>(lines.size())-visible);
            const int start=std::clamp(mpiDidacticRow_,0,mpiDidacticMaxOffset_);
            std::vector<Element> rows;
            for(int i=start;i<std::min(start+visible,static_cast<int>(lines.size()));++i)rows.push_back(lines[i]);
            return ftxui::vbox({ftxui::vbox(std::move(rows))|ftxui::flex,
                ftxui::text("Líneas "+std::to_string(start+1)+"-"+std::to_string(std::min(start+visible,static_cast<int>(lines.size())))+
                    "/"+std::to_string(lines.size())+" · ↑↓ Home/End")|ftxui::dim});
        });
        return panel("DIDÁCTICA MPI · CAPTURA DETENIDA",std::move(content));
    }

    Element renderMPIDidactic(std::shared_ptr<const DidacticFrame> snapshot) {
        const auto& f=*snapshot;
        if(!f.error_message.empty())return renderMPIError(f);
        const bool tiny=controls::terminalSize().columns<=44 || controls::terminalSize().rows<=20;
        const bool hybrid=state_.didactic->isHybrid();
        const auto stage=f.stages.empty()?DidacticStage::MPIState:f.stages.at(f.stage_index);
        const auto playbackColor=colorsEnabled()?ftxui::Color(f.playing?ftxui::Color::RGB(98,232,137):ftxui::Color::RGB(224,185,112)):ftxui::Color(ftxui::Color::Default);
        const auto accent=colorsEnabled()?identityCyan():ftxui::Color(ftxui::Color::Default);
        std::vector<Element> status;
        auto playback=ftxui::hbox({ftxui::text(f.is_preparing?"Capturando":f.playing?"Reproduciendo":"En pausa")|ftxui::bold|ftxui::color(playbackColor),
            ftxui::text("   "),ftxui::text(speedLabel(f.speed))|ftxui::bold|ftxui::color(accent)});
        if(tiny) {status.push_back(ftxui::text("Generación "+std::to_string(f.viewed_generation)));status.push_back(std::move(playback));}
        else status.push_back(ftxui::hbox({ftxui::text("Generación "+std::to_string(f.viewed_generation)),ftxui::text("   "),std::move(playback)}));
        status.push_back(ftxui::paragraph(f.stages.empty()?"Paso pendiente":
            "Paso "+std::to_string(f.stage_index+1)+" de "+std::to_string(f.stages.size())+"    "+didactic_view::stage(stage))|ftxui::bold|ftxui::color(accent));
        Element content=ftxui::text("Sin captura disponible. R reinicia; Esc cierra.");
        {
            const auto trace=f.mpi_trace;
            if(trace)mpiDidacticRank_=std::clamp(mpiDidacticRank_,0,static_cast<int>(trace->ranks.size())-1);
            const auto selected=hybrid?std::optional{mpiSelectedRow_}:std::nullopt;
            content=ui::allocatedElement([this,trace,stage,selected,error=f.error_message,visibleGeneration=f.viewed_generation,capturedGeneration=f.captured_generation](int w,int h) {
                const bool multiple=trace && error.empty() && w>=110 && h>=14 && mpiDidacticView_!=2;
                std::vector<didactic_view::Blocks> columns;
                if(!trace)columns.push_back({{"Sin captura disponible; esperando al trabajador.",{}},{"R reinicia; Esc cierra.",{}}});
                else if(multiple) {
                    columns.push_back(didactic_view::global(*trace,stage,false,selected));
                    columns.push_back(mpiLocalBlocks(*trace,stage,selected));
                } else if(mpiDidacticView_==0) columns.push_back(didactic_view::global(*trace,stage,false,selected));
                else if(mpiDidacticView_==1) columns.push_back(mpiLocalBlocks(*trace,stage,selected));
                else {
                    auto help=didactic_view::explanation(*trace,mpiDidacticRank_,stage);
                    help.insert(help.begin(),{{"AYUDA MPI · D vuelve a la vista anterior",{},true},
                        {"Captura MPI real; reproducción por etapas, no orden individual de ejecución.",{}},
                        {"Generación visible: "+std::to_string(visibleGeneration)+"   Capturada: "+(capturedGeneration?std::to_string(*capturedGeneration):"pendiente"),{}},
                        {selected && !colorsEnabled()?"O viva · . muerta · ? pendiente. Hilos locales al rank.":"Verde/inversa: viva. Marca de color: proceso. Subrayado: pendiente.",{}},{"",{}}});
                    auto boards=didactic_view::local(*trace,mpiDidacticRank_,stage,true,selected);
                    help.push_back({"",{}});help.insert(help.end(),boards.begin(),boards.end());
                    columns.push_back(std::move(help));
                }
                const int cw=std::max(8,w/static_cast<int>(columns.size())-2);
                std::vector<std::vector<Element>> wrapped;
                int maxRows=0;
                int selectionLine=-1;
                for(std::size_t col=0;col<columns.size();++col) {
                    auto rows=mpiDidacticRows(columns[col],cw,-1,col==static_cast<std::size_t>(multiple?mpiDidacticView_:0)
                        ?&selectionLine:nullptr);
                    maxRows=std::max(maxRows,static_cast<int>(rows.size()));wrapped.push_back(std::move(rows));
                }
                const int visible=std::max(1,h-1);
                mpiDidacticMaxOffset_=std::max(0,maxRows-visible);
                if(mpiFollowRow_ && selectionLine>=0) {
                    mpiDidacticRow_=std::clamp(mpiDidacticRow_,std::max(0,selectionLine-visible+1),selectionLine);
                    mpiFollowRow_=false;
                }
                const int start=std::clamp(mpiDidacticRow_,0,mpiDidacticMaxOffset_);
                std::vector<Element> panels;
                for(const auto& lines:wrapped) {
                    std::vector<Element> rows;
                    for(int y=start;y<std::min(start+visible,static_cast<int>(lines.size()));++y)rows.push_back(lines[y]);
                    panels.push_back(ftxui::vbox(std::move(rows))|ftxui::size(ftxui::WIDTH,ftxui::EQUAL,cw)|ftxui::flex);
                    if(panels.size()<wrapped.size()*2-1)panels.push_back(ftxui::separator());
                }
                return ftxui::vbox({ftxui::hbox(std::move(panels))|ftxui::flex,
                    ftxui::text("Líneas "+std::to_string(start+1)+"-"+std::to_string(std::min(maxRows,start+visible))+"/"+std::to_string(maxRows)+
                        (selected && mpiDidacticView_==0?" · PgUp/PgDn":" · ↑↓ Home/End"))});
            });
        }
        static constexpr const char* views[]={"global","local","ayuda"};
        std::string context="Procesos "+std::to_string(f.observed_processes?f.observed_processes:f.requested_processes)+
            (f.observed_processes?"":" solicitados")+"    Vista "+views[mpiDidacticView_];
        if(hybrid) context+=" R"+std::to_string(mpiDidacticRank_);
        else if(mpiDidacticView_==1) context+="    Proceso R"+std::to_string(mpiDidacticRank_);
        if(hybrid && f.mpi_trace) {
            const auto& rank=f.mpi_trace->ranks[mpiDidacticRank_];
            if(mpiSelectedRow_>=rank.partition.firstRow && mpiSelectedRow_<rank.partition.endRow()) {
                context+=" g"+std::to_string(mpiSelectedRow_);
                if(stage==DidacticStage::MPIThreadWork)
                    if(const auto thread=didactic_view::threadForRow(rank,mpiSelectedRow_))
                        context+=" · R"+std::to_string(mpiDidacticRank_)+"/H"+std::to_string(*thread);
            }
        }
        status.push_back(ftxui::paragraph(context));
        if(f.observed_processes && f.requested_processes!=f.observed_processes)
            status.push_back(ftxui::paragraph("Solicitados: "+std::to_string(f.requested_processes)+"   Observados: "+std::to_string(f.observed_processes))|
                ftxui::bold|ftxui::color(colorsEnabled()?ftxui::Color::RGB(224,185,112):ftxui::Color(ftxui::Color::Default)));
        if(!tiny) status.push_back(ftxui::text(" "));
        if(tiny)return ftxui::vbox({ftxui::vbox(std::move(status)),std::move(content)|ftxui::flex})|ftxui::border;
        return panel(hybrid?"DIDÁCTICA MPI + OpenMP":"DIDÁCTICA MPI",ftxui::vbox({ftxui::vbox(std::move(status)),std::move(content)|ftxui::flex}));
    }

    std::string didacticThreadSummary(const DidacticFrame& frame) const {
        const auto working=std::count_if(frame.workers.begin(),frame.workers.end(),
            [](const auto& worker) { return worker.cells_processed>0; });
        return "Hilos: "+std::to_string(frame.requested_threads)+" solicitados · "+
            std::to_string(frame.effective_threads)+" creados · "+std::to_string(working)+" con trabajo";
    }

    Element renderCompactDidactic(std::shared_ptr<const DidacticFrame> snapshot) {
        const auto& frame = *snapshot;
        std::vector<Element> rows;
        rows.push_back(ftxui::paragraph("REPRODUCCIÓN DIDÁCTICA · No es ejecución en vivo") | ftxui::color(ftxui::Color::Cyan));
        rows.push_back(ftxui::paragraph("Generación actual " + std::to_string(frame.current_generation) +
            " · " + std::to_string(frame.current_alive) + " vivas · NEXT " + std::to_string(frame.next_alive)));
        rows.push_back(ftxui::paragraph(frame.engine_name +
            (frame.engine_name == "OpenMP" ? " · " + didacticThreadSummary(frame) : std::string{})));
        rows.push_back(ftxui::paragraph("Velocidad: " + speedLabel(frame.speed) + " · " + (frame.playing ? "Reproduciendo" : "En pausa")));
        Element body = didacticWorkers_ ? allWorkers(frame) : didacticBoards(snapshot, false);
        return panel("MODO DIDÁCTICO", ftxui::vbox({ftxui::vbox(std::move(rows)), std::move(body) | ftxui::flex}));
    }

    Element allWorkers(const DidacticFrame& frame) {
        std::vector<Element> rows;
        rows.push_back(heading("TRABAJO POR HILO · T tableros"));
        for (const auto& w : frame.workers) {
            std::ostringstream duration;
            duration << std::setprecision(6) << static_cast<double>(w.loop_duration_ns) / 1e6;
            const auto status = w.is_sequential ? "T0 único" : w.progress >= 1.0 ? "completo" : frame.playing ? "activo" : "pendiente";
            rows.push_back(ftxui::paragraph("T" + std::to_string(w.thread_id) + " · filas [" +
                std::to_string(w.first_row) + ", " + std::to_string(w.end_row) + ") · " +
                std::to_string(w.cells_processed) + " celdas · " + duration.str() + " ms · " +
                std::to_string(static_cast<int>(w.progress * 100)) + " % · " + status) |
                ftxui::color(colorsEnabled() ? workerColor(w.color_index) : ftxui::Color::Default));
        }
        if (frame.workers.empty()) rows.push_back(ftxui::text("Sin trabajadores registrados."));
        workerRow_ = std::clamp(workerRow_, 0, static_cast<int>(rows.size()) - 1);
        rows[static_cast<std::size_t>(workerRow_)] = rows[static_cast<std::size_t>(workerRow_)] | ftxui::focus;
        return ftxui::vbox(std::move(rows)) | ftxui::yframe | ftxui::flex;
    }

    Element didacticBoards(std::shared_ptr<const DidacticFrame> snapshot, bool paired) {
        return ui::allocatedElement([this, snapshot, paired](int width, int height) {
            const auto& frame = *snapshot;
            const int panelWidth = paired ? (width - 1) / 2 : width;
            // Each panel owns its title, separator, borders and two partition
            // rows. Reserve the viewport label before fitting the grid.
            if (height < (paired ? 10 : 6) || panelWidth < 4)
                return ftxui::text("Tablero sin espacio. T consulta hilos.");
            auto geom = computeDidacticBoardGeometry(std::max(0, panelWidth - (paired ? 2 : 0)),
                std::max(0, height - (paired ? 7 : 3)), frame.width, frame.height, colorsEnabled());
            didacticViewport_.clamp(frame.height, frame.width, geom.visible_rows, geom.visible_cols);
            geom.row_offset = didacticViewport_.row;
            geom.col_offset = didacticViewport_.column;
            auto board = [&](bool next) {
                auto grid = renderDidacticBoardPanel(frame, geom, next, colorsEnabled(), false);
                const auto title = std::string(next ? "NEXT · generación " : "CURRENT · generación ") +
                    std::to_string(next ? frame.next_generation : frame.current_generation);
                auto indicator = (next ? partitionIndicator(frame) : ftxui::text(" ")) |
                    ftxui::xframe | ftxui::size(ftxui::WIDTH, ftxui::LESS_THAN,
                        panelWidth - (paired ? 2 : 0));
                if (!paired) return ftxui::vbox({heading(title), std::move(indicator), std::move(grid) | ftxui::flex});
                return panel(title + (next ? (frame.fully_revealed ? " · REPRODUCCIÓN COMPLETA" :
                    frame.playing ? " · REPRODUCIENDO" : " · EN PAUSA") : ""),
                    didacticBoardBody(std::move(indicator), std::move(grid)));
            };
            Element boards = paired ? ftxui::hbox({board(false) | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, panelWidth) | ftxui::flex,
                ftxui::text(" "), board(true) | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, panelWidth) | ftxui::flex}) : board(didacticNext_);
            return ftxui::vbox({std::move(boards) | ftxui::flex,
                viewportLabel(didacticViewport_, frame.height, frame.width, geom.visible_rows, geom.visible_cols)});
        });
    }

    Element renderDidactic(std::size_t width, std::size_t height, bool compact) {
        if (!state_.didactic) {
            return panel("VISUALIZACIÓN DIDÁCTICA",
                ftxui::text("No hay un controlador activo."));
        }
        const auto snapshot = std::make_shared<const DidacticFrame>(state_.didactic->snapshot());
        const auto& frame = *snapshot;

        if (state_.didactic->usesMPI()) return renderMPIDidactic(snapshot);

        if (frame.is_preparing) {
            return panel("VISUALIZACIÓN DIDÁCTICA",
                ftxui::vbox({
                    ftxui::text("Preparando generación instrumentada...") |
                        ftxui::color(ftxui::Color::Yellow),
                    ftxui::text("La UI permanece receptiva."),
                }) | ftxui::flex);
        }
        if (!frame.error_message.empty() && frame.phase == DidacticController::Phase::Error) {
            return panel("VISUALIZACIÓN DIDÁCTICA",
                ftxui::vbox({
                    ftxui::text("Error en la generación instrumentada."),
                    ftxui::text(frame.error_message),
                }));
        }

        if (!frame.has_data) return panel("VISUALIZACIÓN DIDÁCTICA",ftxui::text("Sin datos. Pulsa R para reiniciar."));
        if (!ui::roomyTerminal(controls::terminalSize().columns, controls::terminalSize().rows))
            return renderCompactDidactic(snapshot);

        Element boards = didacticWorkers_ ? allWorkers(frame) : didacticBoards(snapshot, true);
        const bool colors = colorsEnabled();
        // Panel de trabajadores: sin flex, toma su tamano natural.
        // Asi no compite con los boards por el espacio vertical.
        Element workersPanel = didacticWorkers_ ? ftxui::text("") : renderDidacticWorkers(frame, colors);

        const std::string generationLine = "Generación actual " +
            std::to_string(frame.current_generation) + " → siguiente " +
            std::to_string(frame.next_generation);
        std::string statusLine = "Motor: " + frame.engine_name;
        if (frame.engine_name == "OpenMP") {
            statusLine += " · " + didacticThreadSummary(frame);
        }

        const std::string warning =
            "REPRODUCCIÓN DIDÁCTICA · No es ejecución en vivo";
        std::string speedLine = "Velocidad: " + speedLabel(frame.speed) +
            "  ·  [" + (frame.playing ? std::string("Reproduciendo")
                                       : std::string("En pausa")) + "]";
        if (frame.fully_revealed) {
            speedLine += "  ·  continuación automática; N etapa en pausa";
        } else if (!frame.playing) {
            speedLine += "  ·  pulse Espacio para reproducir";
        }

        return ftxui::vbox({
            ftxui::text(warning) | ftxui::bold | ftxui::color(ftxui::Color::Cyan),
            heading("MODO DIDÁCTICO · " + state_.path),
            ftxui::paragraph(statusLine) | ftxui::dim,
            ftxui::text(generationLine) | ftxui::dim,
            ftxui::text(" "),
            std::move(boards) | ftxui::flex,
            ftxui::text(" "),
            std::move(workersPanel),
            ftxui::text(speedLine) | ftxui::dim,
        }) | ftxui::border;
    }

    // Indicador de particion horizontal sobre el panel NEXT. Una
    // barra pequena (un caracter por fila logica) con el color del
    // worker responsable. Se renderiza en una sola linea usando
    // ftxui::hbox.
    Element partitionIndicator(const DidacticFrame& frame) {
        if (frame.workers.empty() || frame.height == 0) {
            return ftxui::text("");
        }
        std::vector<Element> segments;
        for (const auto& w : frame.workers) {
            const int span = w.end_row - w.first_row;
            if (span <= 0) continue;
            const std::size_t chars = std::max<std::size_t>(1,
                static_cast<std::size_t>(span));
            // U+2580 '▀' (Upper Half Block) en UTF-8.
            const std::string block(chars * 3, '\0');
            std::string filled;
            filled.reserve(chars * 3);
            for (std::size_t k = 0; k < chars; ++k) {
                filled += "\xE2\x96\x80";
            }
            auto segment=ftxui::text(filled);
            if(colorsEnabled())segment=segment|ftxui::bgcolor(workerColor(w.color_index));
            else segment=segment|ftxui::dim;
            segments.push_back(std::move(segment));
            (void)block;
        }
        return ftxui::hbox(std::move(segments));
    }

    // Panel inferior: lista de trabajadores con su id, filas,
    // celdas, duracion medida y barra de progreso.
    Element renderDidacticWorkers(const DidacticFrame& frame, bool colors) {
        std::vector<Element> rows;
        rows.push_back(ftxui::text("TRABAJO POR HILO") | ftxui::bold);
        if (frame.workers.empty()) {
            rows.push_back(ftxui::text("Sin trabajadores registrados.") | ftxui::dim);
            return ftxui::vbox(std::move(rows));
        }
        // Encabezado
        rows.push_back(ftxui::hbox({
            ftxui::text("ID") | ftxui::bold,
            ftxui::text("  "),
            ftxui::text("Filas") | ftxui::bold,
            ftxui::text("          "),
            ftxui::text("Celdas") | ftxui::bold,
            ftxui::text("   "),
            ftxui::text("Duración") | ftxui::bold,
            ftxui::text("    "),
            ftxui::text("Progreso") | ftxui::bold,
        }) | ftxui::dim);
        // Limite la cantidad de filas mostradas para no romper el
        // panel en terminales pequeñas.
        const std::size_t max_show = 8;
        const std::size_t show = std::min(max_show, frame.workers.size());
        for (std::size_t i = 0; i < show; ++i) {
            const auto& w = frame.workers[i];
            const std::string tlabel = "T" + std::to_string(w.thread_id);
            const std::string rows_label = "[" +
                std::to_string(w.first_row) + ", " +
                std::to_string(w.end_row) + ")";
            const std::string cells_label = std::to_string(w.cells_processed);
            const double dur_ms =
                static_cast<double>(w.loop_duration_ns) / 1.0e6;
            char dur_buf[32];
            std::snprintf(dur_buf, sizeof(dur_buf), "%.3f ms", dur_ms);
            const std::string dur_label = dur_buf;
            const int bar_chars = 20;
            const int filled = std::max(0,
                std::min(bar_chars,
                    static_cast<int>(w.progress * bar_chars + 0.5)));
            // Construimos la barra con dos bloques UTF-8: '·' (punto
            // medio) para vacio y '█' (bloque completo) para lleno.
            std::string bar;
            bar.reserve(bar_chars * 3);
            for (int j = 0; j < filled; ++j) {
                bar += "\xE2\x96\x88";  // '█'
            }
            for (int j = filled; j < bar_chars; ++j) {
                bar += "\xC2\xB7";  // '·'
            }
            const std::string status = w.is_sequential
                ? std::string("T0 único")
                : (w.progress >= 1.0
                    ? std::string("completo")
                    : (frame.playing
                        ? std::string("activo")
                        : std::string("pendiente")));
            Element bar_el = colors
                ? ftxui::text(bar) | ftxui::color(workerColor(w.color_index))
                : ftxui::text(bar) | ftxui::dim;
            rows.push_back(ftxui::hbox({
                ftxui::text(tlabel) | ftxui::bold,
                ftxui::text("  "),
                ftxui::text(rows_label),
                ftxui::text("  "),
                ftxui::text(cells_label),
                ftxui::text("   "),
                ftxui::text(dur_label),
                ftxui::text("    "),
                std::move(bar_el),
                ftxui::text("  "),
                ftxui::text(status) | ftxui::dim,
            }));
        }
        if (frame.workers.size() > show) {
            rows.push_back(ftxui::text(
                "Mostrando " + std::to_string(show) + " de " +
                std::to_string(frame.workers.size()) +
                " trabajadores.") | ftxui::dim);
        }
        return ftxui::vbox(std::move(rows));
    }

    std::string speedLabel(double s) const {
        if (std::abs(s - 0.25) < 1e-9) return "0.25x";
        if (std::abs(s - 0.5) < 1e-9) return "0.5x";
        if (std::abs(s - 1.0) < 1e-9) return "1.0x";
        if (std::abs(s - 2.0) < 1e-9) return "2.0x";
        if (std::abs(s - 4.0) < 1e-9) return "4.0x";
        if (std::abs(s - 8.0) < 1e-9) return "8.0x";
        std::ostringstream out;
        out << std::fixed << std::setprecision(2) << s << "x";
        return out.str();
    }

    std::string footerText() const {
        if (state_.page == Page::ClusterSetup) return "Tab campos · Enter · Esc sesión";
        if (state_.page == Page::ClusterDidactic && clusterPlayback_.leaving)
            return clusterSession_->snapshot().phase == ClusterPhase::Closing
                ? "Esperando cierre colectivo" : "Esc otra vez · cerrar sesión";
        if (state_.page == Page::ClusterDidactic)
            return controls::terminalSize().columns < 50
                ? "V/D vistas · [/] · N · Esp · R · Esc"
                : "V vista · D ayuda · [/] rank · Flechas ventana · N etapa · Esp pausa · +/- · R · Esc sesión";
        if (state_.page == Page::Cluster) {
            const auto cluster = clusterSession_->snapshot();
            const std::string client;
            if (cluster.phase == ClusterPhase::Closing) return "Esperando confirmación";
            if (cluster.phase == ClusterPhase::Lobby)
                return controls::terminalSize().columns < 50 ? "I iniciar · ↑↓ · Esc" :
                    "I/Enter iniciar cluster · ↑↓ desplazar · Esc cerrar lobby";
            if (cluster.phase == ClusterPhase::Ready)
                return controls::terminalSize().columns < 50 ? "Tab · Enter · ↑↓ · Esc" + client :
                    "Tab opción · Enter · ↑↓ desplazar · Esc cerrar" + client;
            if (cluster.active()) return "↑↓ desplazar · Esc cancelar" + client;
            return "Tab campos · Enter activar · Esc menú" + client;
        }
        if(state_.page==Page::CudaDidactic)return controls::terminalSize().columns<80?
            "Esp pausa · G paso · V ayuda · Esc":"Esp reproducir/pausa · +/- velocidad · G paso CUDA · HJKL hilo · [/] bloque · N explora · B bloque · A cobertura · R · U · V ayuda · Esc";
        if(state_.page==Page::Simulation)return controls::terminalSize().columns<80 ? "N paso · Esp · R · M/B ajustes · U · Esc" : "N paso · Esp pausa · R reinicia · M motor · B recursos · U recuperar · Esc menú";
        if(state_.page==Page::CudaBlocks)return "↑↓/1/2/3 · Enter confirma · Esc conserva";
        if(state_.page==Page::Patterns && controls::terminalSize().columns<80)return catalogDetail_?
            "Esp pausa · R · U usar · D lista · ↑↓ mover · M ruta · Esc":"↑↓ lista · Enter ficha · U usar · M ruta · Esc";
        if(state_.page==Page::Main && controls::terminalSize().columns<50)return "↑↓/Tab · Enter · V normal · Q salir";
        if(state_.page==Page::Main && controls::terminalSize().columns<80)return "Q salir · V normal · ↑↓/Tab · Enter · D/B/C/M/R";
        if(state_.page==Page::Didactic && state_.didactic && state_.didactic->usesMPI() && !state_.didactic->errorMessage().empty())
            return "Esc menú · D detalles · ↑↓ desplazar";
        if(state_.page==Page::Didactic && state_.didactic && state_.didactic->isHybrid())
            return "V vista · ↑↓ fila · Enter local · [/] rank · D ayuda · N · Esp · R · M motor · Esc";
        if(state_.page==Page::Didactic && state_.didactic && state_.didactic->usesMPI())
            return controls::terminalSize().columns<=44?"V vista · D ayuda · [/] · N paso · Esp · R · M · Esc":
                "V vista · D ayuda · [/] rank · ↑↓ desplazar · N paso · Esp pausa · +/- · R · M motor · Esc";
        if (clusterBenchmarkMode_ && state_.page == Page::ComparisonConfig)
            return "Tab campos · Enter · Esc sesión";
        if (clusterBenchmarkMode_ && state_.page == Page::ExperimentExecution) {
            const auto execution = experiment().snapshot();
            if (execution.active())
                return cancelClusterBenchmark_ ? "Esc otra vez · cerrar el grupo de inmediato" :
                    clusterCancelAsking_ ? "S sí, cancelar · N no, seguir" : "Esc · cancelar el benchmark";
            if (execution.phase == ExecutionPhase::Finished) return "←→ pestañas · D detalles · E CSV · Esc sesión";
            return "Esc sesión";
        }
        const auto terminal = controls::terminalSize();
        if (state_.page==Page::ExperimentExecution || state_.page==Page::BenchmarkResults) {
            const auto snapshot=experiment().snapshot();
            if(snapshot.active() && (state_.page==Page::ExperimentExecution || !snapshot.latest))
                return state_.page==Page::ExperimentExecution ?
                    "Esc configuración (la ejecución continúa)" :
                    "Esc Benchmark (la ejecución continúa)";
        }
        if (!ui::roomyTerminal(terminal.columns, terminal.rows)) {
            switch (state_.page) {
                case Page::Patterns: return catalogDetail_
                    ? "D lista · Flechas tablero · Esp pausa · R · U usar · M ruta · Esc"
                    : "↑↓ lista · Enter ficha · Esp pausa · R · U usar · M ruta · Esc";
                case Page::Didactic: return didacticWorkers_
                    ? "T tableros · ↑↓/PgUp/PgDn hilos · N etapa · Esp · R · +/- · M motor · Esc"
                    : "V vista · T hilos · Flechas tablero · N etapa · Esp · R · +/- · M motor · Esc";
                case Page::ComparisonConfig:
                case Page::BenchmarkScaling: return "Tab/Mayús+Tab campos · Enter · Esc";
                case Page::ExperimentExecution:
                case Page::BenchmarkResults: return "←→ vistas · ↑↓ desplazar · Esc volver";
                default: break;
            }
        }
        switch (state_.page) {
            case Page::CudaDidactic:
            case Page::Simulation:
            case Page::CudaBlocks: return {};
            case Page::Cluster:
            case Page::ClusterSetup:
            case Page::ClusterDidactic: return {};
            case Page::Main: return "Q salir · V normal · ↑↓/Tab · Enter · D/B modos · C catálogo · M/R ajustes";
            case Page::Patterns: return catalogDetail_
                ? "D lista · Flechas tablero · Esp pausa · R reiniciar · U usar · M ruta · Esc"
                : "↑↓ lista · Enter ficha · Esp pausa · R reiniciar · U usar · M ruta · Esc";
            case Page::Engines: return isDidacticEngineMenu()?"↑↓ · Enter confirma · Esc volver":
                "↑↓ · Enter · S/O/M/G motor · Esc volver";
            case Page::Threads: return "↑↓ navegar · Enter seleccionar · Esc volver";
            case Page::PathInput:return "Enter valida · Esc conserva el candidato anterior";
            case Page::MPIInput:
            case Page::ThreadInput: return "Enter confirmar · Esc cancelar";
            case Page::HybridInput: return "Tab campos · Enter confirmar · Esc cancelar";
            case Page::BenchmarkMenu: return "↑↓ navegar · Enter seleccionar · Esc menú principal";
            case Page::ExperimentExecution: return (showingComparison() || showingScaling())
                ? ((showingComparisonSamples() || showingComparisonMethod() || showingScalingSamples() || showingScalingMethod())?"←→ pestañas   D detalles   ↑↓ desplazar   Esc configuración":"←→ Resumen/Muestras/Método · ↑↓ desplazar · Esc configuración")
                : "↑↓ desplazar · Esc configuración";
            case Page::ComparisonConfig:
            case Page::BenchmarkScaling: return "Tab/Mayús+Tab campos · Enter activar · Esc volver a Benchmark";
            case Page::BenchmarkResults: return (showingComparison() || showingScaling())
                ? ((showingComparisonSamples() || showingComparisonMethod() || showingScalingSamples() || showingScalingMethod())?"←→ pestañas   D detalles   ↑↓ desplazar   Esc Benchmark":"←→ Resumen/Muestras/Método · ↑↓ desplazar · Esc Benchmark")
                : "↑↓ desplazar · Esc volver a Benchmark";
            case Page::Benchmark: return "Esc volver a Benchmark · estados equivalentes";
            case Page::Didactic: return "T tableros/hilos · Flechas mover · N etapa en pausa · Esp pausa · R · +/- · M motor · Esc";
        }
        return {};
    }

    ftxui::ScreenInteractive& screen_;
    DifferentialOutputBuffer& output_;
    InteractiveState state_;
    std::unique_ptr<ClusterSession> clusterSession_;
    struct ClusterPlayback {
        std::optional<std::uint64_t> ticket;
        std::vector<ClusterMember> members;
        std::optional<mpi::WindowTrace> trace;
        mpi::WindowRequest window{}, requested{};
        std::size_t width{}, height{}, generation{}, population{}, stage{};
        std::string label, error;
        int view{}, previousView{}, scroll{}, pageRows{1}, maxScroll{};
        double speed{1.0};
        bool loading{}, playing{}, restart{}, leaving{};
    } clusterPlayback_;
    ExperimentFormDraft clusterGenerator_{standardExperimentForm(false, 1, false)};
    std::string clusterSetupError_;
    std::array<ftxui::Component, 4> clusterGeneratorFields_;
    ftxui::Component clusterReadyActions_, clusterBenchmarkButton_, clusterBenchmarkForm_;
    ftxui::Component clusterDidacticButton_, clusterCatalogButton_, clusterGenerateButton_, clusterSetupForm_;
    ClusterSettings clusterDraft_;
    std::string clusterInputError_;
    ftxui::Component clusterForm_, clusterButton_, clusterStartButton_;
    std::array<ftxui::Component, 2> clusterFields_;
    bool clusterDefaultsApplied_{};
    ClusterPhase clusterDisplayPhase_{ClusterPhase::Setup};
    int clusterScroll_{}, clusterPageRows_{1};
    std::vector<std::string> mainItems_;
    std::vector<std::string> benchmarkItems_;
    std::vector<std::string> patternItems_;
    std::vector<std::string> patternActionItems_;
    std::vector<std::string> engineItems_;
    std::vector<std::string> threadItems_;
    std::vector<std::string> blockItems_;
    Page configReturn_{Page::Main};
    std::unique_ptr<SimulationSession> normalSession_;
    ui::BoardViewport normalViewport_;
    CudaDidacticController cudaDidactic_;
    ui::BoardViewport cudaViewport_;
    bool cudaDetail_{false},cudaFollow_{true},cudaCoverage_{false};
    std::size_t cudaDetailRow_{};
    std::chrono::steady_clock::time_point cudaPlaybackTickAt_{};
    PatternCatalog catalog_;
    CatalogPreview catalogPreview_;
    Page pathReturnPage_{Page::Main};
    Page destinationAfterPath_{Page::Main};
    std::atomic<unsigned> pendingEvents_{0};
    std::jthread playbackTimer_;
    std::jthread benchmarkCompletionTimer_;
    std::jthread clusterTicker_;
    std::uint64_t completionPendingId_{},completionDisplayedId_{};
    std::chrono::steady_clock::time_point completionUntil_{};
    std::mutex benchmarkMutex_;
    std::optional<BenchmarkResult> benchmarkResult_;
    std::string benchmarkError_;
    std::thread benchmarkWorker_;
    std::unique_ptr<ExperimentExecution> experiment_, clusterBenchmark_;
    bool clusterBenchmarkMode_{};
    std::atomic<bool> cancelClusterBenchmark_{};
    ClusterBenchmarkLive clusterLive_;
    bool clusterCancelAsking_{};
    std::string clusterExportMessage_;
    bool exitWhenExperimentFinishes_{false};
    bool exitRequested_{false};
    int resultRow_{0}, resultRows_{1};
    int comparisonTab_{0};
    bool comparisonSampleDetails_{false};
    bool comparisonMethodDetails_{false};
    int scalingTab_{0};
    bool scalingSampleDetails_{false};
    bool scalingMethodDetails_{false};
    int workerRow_{0};
    bool catalogNext_{false}, catalogDetail_{false};
    int mpiDidacticHelpReturn_=0;
    bool mpiErrorDetails_=false;
    int mpiDidacticView_=0, mpiDidacticRank_=0, mpiDidacticRow_=0, mpiDidacticMaxOffset_=0, mpiDidacticCol_=0;
    std::size_t mpiSelectedRow_=0;
    bool mpiFollowRow_=false;
    int hybridProcesses_=2,hybridThreads_=2;
    std::string hybridProcessesDraft_,hybridThreadsDraft_,hybridInputError_;
    ftxui::Component hybridInput_,hybridProcessesInput_,hybridThreadsInput_;
    std::vector<std::string> didacticEngineItems_{"Secuencial","OpenMP","MPI","MPI + OpenMP","Volver"};
    int didacticEngineSelection_=0;
    ftxui::Component didacticEngineMenu_;
    bool didacticNext_{true}, didacticWorkers_{false};
    std::chrono::steady_clock::time_point didacticTickAt_{};
    int detailRow_{0};
    ui::BoardViewport catalogViewport_, didacticViewport_;
    ftxui::Component comparisonForm_, scalingForm_;
    ftxui::Component mainMenu_;
    ftxui::Component benchmarkMenu_;
    ftxui::Component patternMenu_;
    ftxui::Component patternActionsMenu_;
    ftxui::Component engineMenu_;
    ftxui::Component threadMenu_;
    ftxui::Component blockMenu_;
    ftxui::Component pathInput_;
    ftxui::Component threadInput_;
    ftxui::Component mpiInput_;
    ftxui::Component passiveView_ = ftxui::Renderer([] { return ftxui::text(""); });
    ftxui::Component benchmarkView_ = ftxui::Renderer([] { return ftxui::text(""); });
    ftxui::Component didacticView_ = ftxui::Renderer([] { return ftxui::text(""); });
};

} // namespace

int runFtxuiApp() {
    std::streambuf* original = std::cout.rdbuf();
    DifferentialOutputBuffer differentialOutput(original);
    std::cout.rdbuf(&differentialOutput);
    try {
        auto screen = ftxui::ScreenInteractive::Fullscreen();
        auto app = ftxui::Make<InteractiveApp>(screen, differentialOutput);
        screen.Loop(app);
    } catch (...) {
        std::cout.rdbuf(original);
        throw;
    }
    std::cout.rdbuf(original);
    return 0;
}

} // namespace conway::app
