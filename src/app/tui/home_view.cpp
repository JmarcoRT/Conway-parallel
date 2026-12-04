#include "home_view.hpp"

#include "chrome.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <map>
#include <numeric>
#include <sstream>
#include <thread>

namespace conway::app {

using namespace ftxui;

namespace {

// Rows of a pattern: 'O' alive.
using Pattern = std::vector<const char*>;

const Pattern glider{".O.", "..O", "OOO"};
const Pattern spaceship{".O..O", "O....", "O...O", "OOOO."};
const Pattern rPentomino{".OO", "OO.", ".O."};
const Pattern pulsar{
    "..OOO...OOO..", ".............", "O....O.O....O", "O....O.O....O", "O....O.O....O", "..OOO...OOO..",
    ".............", "..OOO...OOO..", "O....O.O....O", "O....O.O....O", "O....O.O....O", ".............",
    "..OOO...OOO.."};
const Pattern gun{
    "........................O...........", "......................O.O...........",
    "............OO......OO............OO", "...........O...O....OO............OO",
    "OO........O.....O...OO..............", "OO........O...O.OO....O.O...........",
    "..........O.....O.......O...........", "...........O...O....................",
    "............OO......................"};

Color mix(double position) {
    // Green, cyan and blue from left to right.
    constexpr std::array<std::array<int, 3>, 3> stops{{{98, 232, 137}, {83, 191, 208}, {110, 150, 255}}};
    const double scaled = std::clamp(position, 0.0, 1.0) * 2;
    const int low = std::min(1, static_cast<int>(scaled));
    const double t = scaled - low;
    const auto channel = [&](int i) {
        return static_cast<std::uint8_t>(stops[low][i] + t * (stops[low + 1][i] - stops[low][i]));
    };
    return Color::RGB(channel(0), channel(1), channel(2));
}

const Color muted = Color::RGB(168, 180, 188);

Element soft(std::string value) {
    auto element = text(std::move(value));
    return colorsEnabled() ? element | color(muted) : element | dim;
}

Element card(const std::string& title, Elements rows) {
    rows.insert(rows.begin(), separator());
    rows.insert(rows.begin(), heading(title));
    return vbox(std::move(rows)) | border;
}

// Title inside the top border: the cards under the menu are short.
Element framed(const std::string& title, Elements rows) {
    return window(heading(" " + title + " "), vbox(std::move(rows)));
}

std::string fixed(double value, int decimals) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.*f", decimals, value);
    return buffer;
}

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> fields;
    std::string field;
    bool quoted = false;
    for (const char c : line) {
        if (c == '"') quoted = !quoted;
        else if (c == ',' && !quoted) {
            fields.push_back(std::move(field));
            field.clear();
        } else if (c != '\r') field += c;
    }
    fields.push_back(std::move(field));
    return fields;
}

std::string friendlyName(const std::string& id) {
    const auto colon = id.find(':');
    const auto kind = id.substr(0, colon);
    auto value = colon == std::string::npos ? std::string() : id.substr(colon + 1);
    if (const auto x = value.find('x'); x != std::string::npos) value.replace(x, 1, "×");
    if (kind == "sequential") return "Secuencial";
    if (kind == "openmp") return "OpenMP " + value;
    if (kind == "mpi") return "MPI " + value;
    if (kind == "mpi_openmp") return "MPI+OpenMP " + value;
    if (kind == "cuda") return "CUDA " + value;
    if (kind == "mpi-distributed") return "Clúster " + value + " nodos";
    return id;
}

std::optional<ResultCard> loadResult(const std::filesystem::path& folder, bool cluster, std::string& gpu) {
    std::ifstream metadata(folder / "metadata.csv");
    std::string width, height, line;
    while (std::getline(metadata, line)) {
        const auto fields = split(line);
        if (fields.size() < 3) continue;
        if (fields[1] == "input.width") width = fields[2];
        else if (fields[1] == "input.height") height = fields[2];
        else if (gpu.empty() && fields[1].ends_with(".device_name")) gpu = fields[2];
    }
    std::ifstream summary(folder / "summary.csv");
    if (!std::getline(summary, line)) return std::nullopt;
    std::map<std::string, std::size_t> columns;
    const auto header = split(line);
    for (std::size_t i = 0; i < header.size(); ++i) columns[header[i]] = i;
    for (const auto* name : {"configuration_id", "median_ms", "speedup", "timing_scope"})
        if (!columns.count(name)) return std::nullopt;
    ResultCard result{std::string(cluster ? "CLÚSTER" : "BENCHMARK LOCAL") + " · " + width + " × " + height, {}};
    while (std::getline(summary, line)) {
        const auto fields = split(line);
        if (fields.size() < header.size()) continue;
        ResultLine item;
        item.name = friendlyName(fields[columns["configuration_id"]]);
        try {
            item.milliseconds = std::stod(fields[columns["median_ms"]]);
            const auto& speedup = fields[columns["speedup"]];
            item.speedup = speedup.empty() ? 0 : std::stod(speedup);
        } catch (const std::exception&) {
            continue;  // Engines without a valid sample.
        }
        item.estimated = fields[columns["timing_scope"]].starts_with("estimated");
        result.lines.push_back(std::move(item));
    }
    if (result.lines.empty()) return std::nullopt;
    return result;
}

}

const std::vector<ResultCard>& ExportedResults::read(const std::filesystem::path& folder) {
    const auto now = std::chrono::steady_clock::now();
    if (last_ != std::chrono::steady_clock::time_point{} && now - last_ < std::chrono::seconds(5)) return cards_;
    last_ = now;
    cards_.clear();
    // Folder names end in <milliseconds>-<id>.
    std::array<std::pair<std::string, std::filesystem::path>, 2> newest;
    std::error_code error;
    for (std::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        const auto name = it->path().filename().string();
        const bool local = name.starts_with("benchmark-local-"), cluster = name.starts_with("benchmark-cluster-");
        if (!local && !cluster) continue;
        const auto id = name.rfind('-');
        const auto stamp = name.rfind('-', id - 1);
        if (id == std::string::npos || stamp == std::string::npos) continue;
        const auto when = name.substr(stamp + 1, id - stamp - 1);
        auto& best = newest[cluster ? 1 : 0];
        if (when > best.first) best = {when, it->path()};
    }
    for (int origin = 0; origin < 2; ++origin)
        if (!newest[origin].first.empty())
            if (auto result = loadResult(newest[origin].second, origin == 1, gpu_)) cards_.push_back(std::move(*result));
    return cards_;
}

std::string processorName() {
    std::ifstream info("/proc/cpuinfo");
    for (std::string line; std::getline(info, line);)
        if (line.starts_with("model name"))
            if (const auto colon = line.find(':'); colon != std::string::npos) return line.substr(colon + 2);
    return "Procesador";
}

void LifeBackdrop::seed() {
    cells_.assign(static_cast<std::size_t>(width_) * height_, 0);
    previous_.clear();
    age_ = quiet_ = 0;
    const auto place = [&](const Pattern& pattern, int top, int left, bool mirrored = false) {
        const int size = static_cast<int>(std::string(pattern[0]).size());
        for (int r = 0; r < static_cast<int>(pattern.size()); ++r)
            for (int c = 0; c < size; ++c)
                if (pattern[r][c] == 'O') {
                    const int column = left + (mirrored ? size - 1 - c : c);
                    cells_[((top + r + height_) % height_) * width_ + (column + width_) % width_] = 1;
                }
    };
    const auto soup = [&](int percent) {
        std::uniform_int_distribution<int> chance(0, 99);
        for (auto& cell : cells_) cell = chance(random_) < percent;
    };
    switch (scene_) {
        case 0:  // Gliders.
            for (int top = 1, k = 0; top + 4 < height_; top += 8)
                for (int left = 2 + (k++ % 2) * 6; left + 4 < width_; left += 14) place(glider, top, left);
            break;
        case 1:  // Two groups pulsing in step.
            if (width_ >= 32 && height_ >= 15) {
                const int top = (height_ - 13) / 2;
                place(pulsar, top, width_ / 4 - 6);
                place(pulsar, top, 3 * width_ / 4 - 6);
            } else soup(25);
            break;
        case 2: soup(30); break;
        case 3:
            if (width_ >= 40 && height_ >= 14) place(gun, std::max(1, height_ / 6), (width_ - 36) / 2);
            else soup(22);
            break;
        case 4:  // A fleet.
            for (int top = 2, k = 0; top + 4 < height_; top += 8)
                for (int left = 1 + (k++ % 3) * 5; left + 6 < width_; left += 18) place(spaceship, top, left, k % 2);
            break;
        case 5:
            place(rPentomino, height_ / 2, width_ / 3);
            place(rPentomino, height_ / 3, 2 * width_ / 3);
            break;
        default: soup(18); break;
    }
}

void LifeBackdrop::step() {
    std::vector<char> next(cells_.size());
    for (int r = 0; r < height_; ++r)
        for (int c = 0; c < width_; ++c) {
            int neighbours = 0;
            for (int dr = -1; dr <= 1; ++dr)
                for (int dc = -1; dc <= 1; ++dc)
                    if (dr || dc) neighbours += cells_[((r + dr + height_) % height_) * width_ + (c + dc + width_) % width_];
            const auto i = static_cast<std::size_t>(r) * width_ + c;
            next[i] = neighbours == 3 || (cells_[i] && neighbours == 2);
        }
    // A still or period-2 board gets a new start after a while.
    quiet_ = next == previous_ ? quiet_ + 1 : 0;
    previous_ = std::move(cells_);
    cells_ = std::move(next);
    ++age_;
    const bool oscillator = scene_ == 1;
    const bool dead = std::none_of(cells_.begin(), cells_.end(), [](char cell) { return cell; });
    if (dead || (!oscillator && quiet_ > 12) || (!oscillator && age_ > 600)) seed();
}

Element LifeBackdrop::render(int scene, int columns, int rows, std::chrono::steady_clock::time_point now,
                             bool color_, bool ascii) {
    // Two cells per character, one above the other.
    const int width = std::max(1, columns), height = std::max(1, rows) * 2;
    if (scene != scene_ || width != width_ || height != height_) {
        scene_ = scene;
        width_ = width;
        height_ = height;
        seed();
        advanced_ = now;
    }
    if (now - advanced_ >= period) {
        step();
        advanced_ = now;
    }
    Elements lines;
    for (int r = 0; r < height_; r += 2) {
        Elements parts;
        std::string run;
        int band = 0;
        const auto flush = [&](int nextBand) {
            if (!run.empty()) {
                auto part = text(run);
                parts.push_back(color_ ? part | color(mix(band / 11.0)) : part);
                run.clear();
            }
            band = nextBand;
        };
        for (int c = 0; c < width_; ++c) {
            const int current = c * 12 / width_;
            if (current != band) flush(current);
            const bool top = cells_[static_cast<std::size_t>(r) * width_ + c];
            const bool bottom = cells_[static_cast<std::size_t>(r + 1) * width_ + c];
            if (ascii) run += top || bottom ? "o" : " ";
            else run += top && bottom ? "█" : top ? "▀" : bottom ? "▄" : " ";
        }
        flush(0);
        lines.push_back(hbox(std::move(parts)));
    }
    return vbox(std::move(lines));
}

Element previewCard(LifeBackdrop& life, int selection, const std::string& label, int width, int height) {
    static const std::array<std::array<const char*, 2>, 7> notes{{
        {"Mira generación a generación cómo cada motor", "reparte filas, hilos, procesos o bloques."},
        {"PC ●━━━ MPI ━━━● Laptop", "El tablero se reparte entre equipos y se calcula a la vez."},
        {"El mismo tablero para todos los motores:", "tiempos, aceleración y resultado verificado."},
        {"Cañones, naves y osciladores listos", "para reproducir y usar como entrada."},
        {"Secuencial · OpenMP · MPI · CUDA", "Elige quién calcula cada generación."},
        {"Hilos, procesos o bloques:", "ajusta los recursos del motor elegido."},
        {"Cierra las sesiones abiertas y sale.", "¡Hasta la próxima generación!"},
    }};
    const auto theme = ui::theme::current();
    const auto scene = std::clamp(selection, 0, 6);
    const int inner = std::max(1, width - 4);
    // Border, title, separator and the three lines under the board.
    const int boardRows = std::max(1, height - 7);
    Elements rows;
    rows.push_back(life.render(scene, inner, boardRows, std::chrono::steady_clock::now(), colorsEnabled(), theme.ascii) | hcenter);
    rows.push_back(filler());
    rows.push_back(separatorLight());
    for (const auto* note : notes[scene]) {
        std::string line = note;
        if (theme.ascii && scene == 1 && line.starts_with("PC")) line = "PC o--- MPI ---o Laptop";
        rows.push_back(soft(ui::theme::clip(line, inner, theme)) | hcenter);
    }
    // The last entry keeps a single "Salir" on screen: the one of the menu.
    return card("VISTA PREVIA · " + (scene == 6 ? std::string("Despedida") : label), {vbox(std::move(rows)) | flex}) | flex;
}

Element equipmentCard(const MachineMonitor& machine, const std::string& processor,
                      const std::string& gpu, int width, int height) {
    const auto theme = ui::theme::current();
    const int inner = std::max(10, width - 4);
    static const std::array<const char*, 8> levels{"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
    Elements rows;
    rows.push_back(text(ui::theme::clip(processor, inner, theme)) | bold);
    rows.push_back(text(std::to_string(std::thread::hardware_concurrency()) + " hilos lógicos"));
    const auto& threads = machine.threads();
    if (!threads.empty()) {
        Elements use{text("CPU  ")};
        for (std::size_t i = 0; i < threads.size() && static_cast<int>(i) < inner - 12; ++i) {
            const auto level = static_cast<std::size_t>(std::clamp(threads[i], 0.0, 0.999) * levels.size());
            auto glyph = text(theme.ascii ? std::string(1, static_cast<char>('0' + level)) : levels[level]);
            use.push_back(colorsEnabled() ? glyph | color(mix(static_cast<double>(i) / threads.size())) : glyph);
        }
        const double mean = std::accumulate(threads.begin(), threads.end(), 0.0) / threads.size();
        use.push_back(text(" " + fixed(100 * mean, 0) + " %"));
        rows.push_back(hbox(std::move(use)));
    }
    if (machine.totalGiB() > 0)
        rows.push_back(hbox({text("RAM  "),
                             ui::theme::bar(machine.usedGiB() / machine.totalGiB(),
                                            static_cast<std::size_t>(std::clamp(inner - 22, 6, 28)),
                                            ui::theme::Tone::Title, theme),
                             text(" " + fixed(machine.usedGiB(), 1) + "/" + fixed(machine.totalGiB(), 1) + " GiB")}));
#ifdef CONWAY_HAS_CUDA
    rows.push_back(text(ui::theme::clip("GPU  " + (gpu.empty() ? std::string("disponible con CUDA") : gpu), inner, theme)));
#else
    rows.push_back(soft(ui::theme::clip(gpu.empty() ? "GPU  compilado sin CUDA" : "GPU  " + gpu, inner, theme)));
#endif
    rows.resize(std::min<std::size_t>(rows.size(), std::max(1, height - 2)));
    return framed("ESTE EQUIPO", std::move(rows));
}

Element resultsCard(const std::vector<ResultCard>& cards, int width, int height) {
    const auto theme = ui::theme::current();
    const int inner = std::max(20, width - 4);
    const int available = std::max(1, height - 2);
    Elements rows;
    std::string title = "ÚLTIMO BENCHMARK";
    if (cards.empty()) {
        rows.push_back(text("Todavía no hay resultados exportados."));
        rows.push_back(soft("Ejecuta un benchmark y pulsa E al terminar."));
    }
    int used = static_cast<int>(rows.size());
    for (std::size_t k = 0; k < cards.size(); ++k) {
        const auto& result = cards[k];
        const int needed = static_cast<int>(result.lines.size()) + (k ? 2 : 0);
        if (k && used + needed > available) break;
        if (k) rows.push_back(text(" "));
        if (k) rows.push_back(heading(result.title));
        else title = result.title;
        used += needed;
        double slowest = 0;
        for (const auto& line : result.lines) slowest = std::max(slowest, line.milliseconds);
        const int barCells = std::clamp(inner - 38, 0, 60);
        for (std::size_t i = 0; i < result.lines.size(); ++i) {
            const auto& line = result.lines[i];
            Elements row{text(line.name) | size(WIDTH, EQUAL, 17)};
            if (barCells >= 6 && slowest > 0) {
                auto bar = text(ui::theme::barText(std::max(line.milliseconds / slowest, 1.0 / barCells),
                                                   static_cast<std::size_t>(barCells), theme));
                row.push_back(colorsEnabled()
                    ? bar | color(mix(static_cast<double>(i) / std::max<std::size_t>(1, result.lines.size() - 1))) : bar);
            }
            row.push_back(text(" " + ui::theme::duration(line.milliseconds) + (line.estimated ? " est." : "")) |
                          size(WIDTH, EQUAL, 16));
            if (line.speedup > 1.05) row.push_back(text(fixed(line.speedup, line.speedup < 10 ? 1 : 0) + "×") | bold);
            rows.push_back(hbox(std::move(row)));
        }
    }
    if (static_cast<int>(rows.size()) > available) rows.resize(available);
    return framed(title, std::move(rows)) | flex;
}

}
