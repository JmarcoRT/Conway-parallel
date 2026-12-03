// Cluster Benchmark execution screen: shared theme, remaining-time model and
// the rendered screen at 80x24, 100x30, 120x35 and 160x45 in every state.
#include "app/cluster_run_view.hpp"
#include "ui/theme.hpp"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/string.hpp>
#include <cassert>
#include <cmath>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace conway::app;
namespace theme = conway::ui::theme;
using namespace std::chrono_literals;

namespace {

int failures = 0;
void check(bool condition, const std::string& what) {
    if (!condition) {
        ++failures;
        std::cerr << "FALLO: " << what << "\n";
    }
}

std::vector<std::string> split(const std::string& text) {
    std::vector<std::string> lines;
    std::stringstream stream(text);
    for (std::string line; std::getline(stream, line);) {
        // Drop SGR sequences and the trailing reset FTXUI adds.
        std::string plain;
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line[i] == '\x1b') {
                while (i < line.size() && !(line[i] >= '@' && line[i] <= '~' && line[i] != '[')) ++i;
                continue;
            }
            if (line[i] != '\r') plain += line[i];
        }
        lines.push_back(plain);
    }
    return lines;
}

// The whole screen as the app frames it: a border around the view's box.
std::vector<std::string> render(const ClusterRunInput& input, int columns, int rows, const theme::Theme& look) {
    const auto layout = theme::layoutFor(static_cast<std::size_t>(columns), static_cast<std::size_t>(rows));
    auto document = renderClusterRun(input, layout, columns - 2, rows - 2, look) | ftxui::border;
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(columns), ftxui::Dimension::Fixed(rows));
    ftxui::Render(screen, document);
    return split(screen.ToString());
}

std::string joined(const std::vector<std::string>& lines) {
    std::string text;
    for (const auto& line : lines) text += line + "\n";
    return text;
}

bool contains(const std::vector<std::string>& lines, const std::string& needle) {
    return joined(lines).find(needle) != std::string::npos;
}

// Every row keeps its width and both borders: clipping never breaks the frame.
void checkFrame(const std::vector<std::string>& lines, int columns, int rows, const std::string& name,
                bool ascii) {
    check(static_cast<int>(lines.size()) == rows, name + ": filas " + std::to_string(lines.size()));
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        check(ftxui::string_width(line) == columns,
              name + ": ancho de la fila " + std::to_string(i) + " = " + std::to_string(ftxui::string_width(line)));
        const bool edge = i == 0 || i + 1 == lines.size();
        const std::string left = edge ? (i == 0 ? "╭" : "╰") : "│";
        const std::string right = edge ? (i == 0 ? "╮" : "╯") : "│";
        check(line.rfind(left, 0) == 0, name + ": borde izquierdo de la fila " + std::to_string(i));
        check(line.size() >= right.size() && line.compare(line.size() - right.size(), right.size(), right) == 0,
              name + ": borde derecho de la fila " + std::to_string(i));
        if (ascii && !edge) {
            // Inside the frame, ASCII mode emits no other non-ASCII glyph than
            // the accented Spanish letters and × of the plain text.
            const auto inner = line.substr(std::string("│").size(), line.size() - 2 * std::string("│").size());
            for (const char* glyph : {"✓", "✗", "▶", "·", "●", "█", "░", "→", "…"})
                check(inner.find(glyph) == std::string::npos, name + ": glifo UTF-8 en ASCII: " + glyph);
        }
    }
}

const LiveClock::time_point t0 = LiveClock::time_point{} + 1h;

ClusterBenchmarkPlan plan() { return {4000, 4000, 200, 4, 1, 3}; }

ClusterBenchmarkLiveView started() {
    ClusterBenchmarkLive live;
    ClusterBenchmarkLiveView view;
    view.running = true;
    view.plan = plan();
    view.started = t0;
    view.rounds.push_back({true, 0, false, {}, {}});
    for (int r = 0; r < 3; ++r) view.rounds.push_back({false, r, r % 2 == 1, {}, {}});
    return view;
}

std::vector<ClusterMember> members() {
    return {{true, 0, "servidor-aula", "10.147.17.1"},
            {true, 1, "DEV-WIN01", "10.147.17.21"},
            {true, 2, "portatil-ana", "10.147.17.22"},
            {true, 3, "pc-luis", "10.147.17.23"}};
}

ClusterProgress nodes(std::uint64_t id, std::uint64_t done, double slowCompute = 0, double stalled = 0) {
    ClusterProgress progress{id, 60, {}};
    for (int rank = 0; rank < 4; ++rank) {
        ClusterNodeProgress node{};
        node.rank = rank;
        node.stage = "simulacion";
        node.done = done;
        node.total = 200;
        node.computeMs = rank == 3 && slowCompute ? slowCompute : 1800.0;
        node.haloMs = rank == 3 ? 200.0 : 600.0;
        node.stalledS = rank == 2 ? stalled : 0.0;
        progress.nodes.push_back(node);
    }
    return progress;
}

// Each state of the screen, as the app would build it.
struct Case {
    std::string name;
    ClusterRunInput input;
    std::vector<std::string> expected;        // At every size.
    std::vector<std::string> expectedNormal;  // From 100x30 on.
    std::vector<std::string> expectedCompact; // At 80x24 only.
};

std::vector<Case> cases() {
    std::vector<Case> all;
    {
        Case c{"calentamiento secuencial", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.referenceMs = 69600;
        c.input.live.current = LiveAttempt{LiveEngine::Sequential, 0, 0, t0 + 70s};
        c.input.live.sequentialGenerations = 50;
        c.input.now = t0 + 80s;
        c.input.members = members();
        c.expected = {"Tablero 4000×4000 · 200 generaciones · P=4", "Referencia ✓", "Calentamiento ▶", "Ronda 1 ·",
                      "Orden: Secuencial → MPI distribuido (calentamiento, no cuenta)", "▶ Secuencial", " 25 %",
                      "(50/200 gen)", "Transcurrido 1 min 20 s"};
        c.expectedNormal = {"Nodos (último intento MPI)", "Sin datos todavía"};
        all.push_back(c);
    }
    {
        Case c{"ronda 1 secuencial primero", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.referenceMs = 13990;
        c.input.live.rounds[0].sequentialMs = 14000;
        c.input.live.rounds[0].mpiMs = 8800;
        c.input.live.current = LiveAttempt{LiveEngine::Sequential, 1, 0, t0 + 40s};
        c.input.live.sequentialGenerations = 100;
        c.input.now = t0 + 47s;
        c.input.members = members();
        c.expected = {"Calentamiento ✓", "Ronda 1 ▶", "Ronda 2 ·", "Orden: Secuencial → MPI distribuido",
                      " 50 %", "Secuencial 14.00 s · MPI 8.80 s · 1.59x (calentamiento, no cuenta)"};
        all.push_back(c);
    }
    {
        Case c{"ronda 2 MPI primero", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.referenceMs = 13990;
        c.input.live.rounds[0].sequentialMs = 14000;
        c.input.live.rounds[0].mpiMs = 8800;
        c.input.live.rounds[1].sequentialMs = 13990;
        c.input.live.rounds[1].mpiMs = 8720;
        c.input.live.current = LiveAttempt{LiveEngine::MPI, 2, 7, t0 + 70s};
        c.input.progress = nodes(7, 120);
        c.input.progress.nodes[0].stage = "simulacion";
        c.input.now = t0 + 75s;
        c.input.members = members();
        c.expected = {"Ronda 1 ✓", "Ronda 2 ▶", "Ronda 3 ·", "Orden: MPI distribuido → Secuencial",
                      "▶ MPI distribuido (P=4)", "✓ reparto", "▶ simulación", "· recolección", " 60 %",
                      "Secuencial 13.99 s · MPI 8.72 s · 1.60x (ronda 1)"};
        c.expectedNormal = {"Nodos (en vivo)", "DEV-WIN01", "▶ simulación 60%", "1800 ms", "Espera de red"};
        all.push_back(c);
    }
    {
        Case c{"nodo lento", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.referenceMs = 13990;
        c.input.live.rounds[0].sequentialMs = 14000;
        c.input.live.rounds[0].mpiMs = 9800;
        c.input.live.current = LiveAttempt{LiveEngine::MPI, 1, 9, t0 + 40s};
        c.input.progress = nodes(9, 80, 4200);
        c.input.now = t0 + 45s;
        c.input.members = members();
        c.expectedCompact = {"! Nodo más lento: pc-luis"};
        c.expectedNormal = {"Más lento: pc-luis", "4200 ms"};
        all.push_back(c);
    }
    {
        Case c{"nodo atascado", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.referenceMs = 13990;
        c.input.live.current = LiveAttempt{LiveEngine::MPI, 0, 3, t0 + 20s};
        c.input.progress = nodes(3, 40, 0, 75);
        c.input.now = t0 + 100s;
        c.input.members = members();
        c.expected = {"! portatil-ana sin avance hace 1 min 15 s en «simulación».", "ss -tni dst 10.147.17.22"};
        all.push_back(c);
    }
    {
        Case c{"cliente caído", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.referenceMs = 13990;
        c.input.live.current = LiveAttempt{LiveEngine::MPI, 0, 3, t0 + 20s};
        c.input.groupError = "El cliente DEV-WIN01 dejó de responder.";
        c.input.now = t0 + 40s;
        c.input.members = members();
        c.expected = {"✗ Grupo MPI perdido: El cliente DEV-WIN01 dejó de responder.", "La app sigue abierta"};
        all.push_back(c);
    }
    {
        Case c{"cancelar: pregunta", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.referenceMs = 13990;
        c.input.live.current = LiveAttempt{LiveEngine::Sequential, 0, 0, t0 + 20s};
        c.input.cancel = ClusterRunInput::Cancel::Asking;
        c.input.now = t0 + 25s;
        c.expected = {"! ¿Cancelar el benchmark? [S]í / [N]o"};
        all.push_back(c);
    }
    {
        Case c{"cancelar: esperando", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.referenceMs = 14000;
        c.input.live.current = LiveAttempt{LiveEngine::Sequential, 0, 0, t0 + 20s};
        c.input.live.sequentialGenerations = 100;
        c.input.cancel = ClusterRunInput::Cancel::Waiting;
        c.input.now = t0 + 27s;
        c.expected = {"esperando a que termine el intento en curso, faltan ~7.00 s",
                      "Esc otra vez cierra el grupo de inmediato."};
        all.push_back(c);
    }
    {
        Case c{"terminado", {}, {}, {}, {}};
        c.input.live = started();
        c.input.live.running = false;
        c.input.live.finished = true;
        c.input.live.ended = t0 + 150s;
        c.input.live.referenceMs = 13990;
        for (auto& round : c.input.live.rounds) { round.sequentialMs = 14000; round.mpiMs = 8750; }
        c.input.now = t0 + 151s;
        c.expected = {"✓ Benchmark completado.", "Transcurrido 2 min 30 s · completado", "Ronda 3 ✓"};
        all.push_back(c);
    }
    return all;
}

void testTheme() {
    using theme::Layout;
    check(theme::layoutFor(79, 30) == Layout::TooSmall, "79 columnas: pequeño");
    check(theme::layoutFor(100, 23) == Layout::TooSmall, "23 filas: pequeño");
    check(theme::layoutFor(80, 24) == Layout::Compact, "80x24: compacto");
    check(theme::layoutFor(120, 29) == Layout::Compact, "120x29: compacto");
    check(theme::layoutFor(100, 30) == Layout::Normal, "100x30: normal");
    check(theme::layoutFor(139, 45) == Layout::Normal, "139x45: normal");
    check(theme::layoutFor(140, 40) == Layout::Wide, "140x40: amplio");

    const auto utf8 = theme::fromEnvironment(nullptr, nullptr, nullptr, "es_ES.UTF-8", nullptr, "xterm-256color");
    check(!utf8.ascii && utf8.color, "locale UTF-8 con color");
    check(theme::fromEnvironment(nullptr, nullptr, nullptr, "C", nullptr, "xterm").ascii, "locale C: ASCII");
    check(theme::fromEnvironment(nullptr, "C", nullptr, "es_ES.UTF-8", nullptr, "xterm").ascii, "LC_ALL manda");
    check(theme::fromEnvironment("1", nullptr, nullptr, "es_ES.UTF-8", nullptr, "xterm").ascii, "CONWAY_ASCII=1");
    check(!theme::fromEnvironment("0", nullptr, nullptr, "C", nullptr, "xterm").ascii, "CONWAY_ASCII=0");
    check(!theme::fromEnvironment(nullptr, nullptr, nullptr, "C.UTF-8", "1", "xterm").color, "NO_COLOR");
    check(!theme::fromEnvironment(nullptr, nullptr, nullptr, "C.UTF-8", nullptr, "dumb").color, "TERM=dumb");

    const theme::Theme ascii{true, false}, fancy{false, true};
    check(theme::icon(theme::Status::Ok, ascii) == "[ok]" && theme::icon(theme::Status::Ok, fancy) == "✓", "icono ok");
    check(theme::icon(theme::Status::Warning, ascii) == "[!]", "icono aviso");
    check(theme::icon(theme::Status::Error, ascii) == "[x]" && theme::icon(theme::Status::Error, fancy) == "✗",
          "icono error");
    check(theme::icon(theme::Status::Running, ascii) == ">" && theme::icon(theme::Status::Pending, ascii) == ".",
          "iconos en curso y pendiente");
    check(theme::clip("simulación", 6, fancy) == "simul…", "recorte UTF-8: " + theme::clip("simulación", 6, fancy));
    check(theme::clip("simulación", 6, ascii) == "simul~", "recorte ASCII");
    check(theme::clip("ñandú", 5, fancy) == "ñandú", "sin recorte");
    check(theme::width(theme::clip("añoñañoña", 4, fancy)) == 4, "ancho tras recorte");
    check(theme::barText(0.5, 10, ascii) == "#####-----", "barra ASCII");
    check(theme::width(theme::barText(0.33, 12, fancy)) == 12, "barra de ancho fijo");
    check(theme::duration(850) == "850 ms" && theme::duration(13990) == "13.99 s", "duraciones cortas");
    check(theme::duration(125000) == "2 min 05 s" && theme::duration(3720000) == "1 h 02 min", "duraciones largas");
}

void testEstimate() {
    // Before any measurement: 4.35 ns x 4000^2 x 200 = 13.92 s sequential and
    // 13.92 / 4 + 5.2 = 8.68 s MPI; 1 reference + 4 rounds of both.
    auto view = started();
    const auto initial = estimateRemaining(view, t0);
    check(!initial.measured, "estimación inicial sin medidas");
    check(std::abs(initial.remainingMs - (5 * 13920 + 4 * 8680)) < 1, "fórmula inicial: " +
          std::to_string(initial.remainingMs));
    // With real rounds the averages replace the formula.
    view.referenceMs = 14000;
    view.rounds[0].sequentialMs = 14000;
    view.rounds[0].mpiMs = 9000;
    view.current = LiveAttempt{LiveEngine::Sequential, 1, 0, t0 + 37s};
    view.sequentialGenerations = 50;
    const auto later = estimateRemaining(view, t0 + 40s);
    check(later.measured, "estimación con medidas");
    // Current sequential at 25 % after 3 s: 9 s left; rest: 1 MPI + 2 rounds.
    check(std::abs(later.remainingMs - (9000 + 9000 + 2 * (14000 + 9000))) < 1, "estimación medida: " +
          std::to_string(later.remainingMs));
    check(std::abs(later.elapsedMs - 40000) < 1, "transcurrido");

    // The live object: overhead learned from a full round.
    ClusterBenchmarkLive live;
    live.begin(plan());
    live.beginAttempt(LiveEngine::Sequential, 0);
    live.endAttempt(14000);
    live.beginAttempt(LiveEngine::MPI, 0);
    live.submitted(5);
    live.endAttempt(9000);
    auto snapshot = live.snapshot();
    check(snapshot.overheadMeasured && std::abs(snapshot.overheadMs - 5500) < 1, "sobrecoste medido");
    check(snapshot.rounds.size() == 4 && snapshot.rounds[0].warmup && snapshot.rounds[2].mpiFirst,
          "orden de rondas alternado");
    live.finish();
    live.stop();
    check(live.snapshot().finished, "stop tras finish no borra el final");
}

void testSlowest() {
    const auto progress = nodes(1, 10, 4200);
    check(slowestNode(progress, members()) == "pc-luis", "nodo lento detectado");
    check(slowestNode(nodes(1, 10), members()).empty(), "nodos equilibrados");
    ClusterProgress old = nodes(1, 10);
    old.nodes[1] = ClusterNodeProgress{1, "", {}, {}, {}, {}, {}};  // Client of the previous version.
    check(!old.nodes[1].reported() && slowestNode(old, members()).empty(), "cliente sin datos no cuenta");
    // A stale report (fewer generations, less compute) is not a slow node.
    auto stale = nodes(1, 180);
    stale.nodes[1].done = 80;
    stale.nodes[1].computeMs = 800;
    check(slowestNode(stale, members()).empty(), "informe atrasado no es nodo lento");
    stale.nodes[1].computeMs = 1600;  // 20 ms/gen vs 10 ms/gen: slow.
    check(slowestNode(stale, members()) == "DEV-WIN01", "cómputo por generación");
}

// NODES from cluster.py: a client of the previous version sends empty fields.
void testNodesMessage() {
    ClusterState state;
    const std::vector<std::string> line{"NODES", "12", "60", "2",
                                        "0", "simulacion", "64", "200", "512", "30", "1",
                                        "1", "", "", "", "", "", ""};
    check(detail::applyClusterMessage(state, line), "NODES aplicado");
    check(state.progress.benchId == 12 && state.progress.nodes.size() == 2, "NODES: id y nodos");
    const auto& server = state.progress.nodes[0];
    check(server.reported() && server.done == 64u && server.total == 200u && server.computeMs == 512.0 &&
          server.haloMs == 30.0 && server.stalledS == 1.0, "NODES: rank 0");
    const auto& old = state.progress.nodes[1];
    check(old.rank == 1 && !old.reported() && !old.done && !old.computeMs && !old.stalledS, "NODES: cliente antiguo");
    bool rejected = false;
    try {
        detail::applyClusterMessage(state, {"NODES", "12", "60", "2", "0", "simulacion"});
    } catch (const std::exception&) {
        rejected = true;
    }
    check(rejected && state.progress.nodes.size() == 2, "NODES malformado rechazado sin perder el estado");
}

void testScreens() {
    const theme::Theme fancy{false, true}, ascii{true, false};
    const std::vector<std::pair<int, int>> sizes{{80, 24}, {100, 30}, {120, 35}, {160, 45}};
    for (const auto& c : cases()) {
        for (const auto& [columns, rows] : sizes) {
            const auto name = c.name + " " + std::to_string(columns) + "x" + std::to_string(rows);
            const auto lines = render(c.input, columns, rows, fancy);
            checkFrame(lines, columns, rows, name, false);
            for (const auto& text : c.expected)
                check(contains(lines, text), name + ": falta «" + text + "»\n" + joined(lines));
            if (columns >= 100)
                for (const auto& text : c.expectedNormal)
                    check(contains(lines, text), name + ": falta «" + text + "»\n" + joined(lines));
            if (columns == 80)
                for (const auto& text : c.expectedCompact)
                    check(contains(lines, text), name + ": falta «" + text + "»\n" + joined(lines));
            if (columns == 80) check(!contains(lines, "Espera de red"), name + ": sin tabla en compacto");
            const auto plainAscii = render(c.input, columns, rows, ascii);
            checkFrame(plainAscii, columns, rows, name + " ASCII", true);
        }
    }
    // Wide: the node panel sits beside the progress, so both share rows.
    {
        auto c = cases()[2];
        const auto lines = render(c.input, 160, 45, fancy);
        bool sideBySide = false;
        for (const auto& line : lines)
            sideBySide |= line.find("Tablero 4000") != std::string::npos && line.find("Nodos (en vivo)") != std::string::npos;
        check(sideBySide, "amplio: nodos junto al progreso\n" + joined(lines));
        const auto ascii160 = render(c.input, 160, 45, ascii);
        check(contains(ascii160, "[ok] reparto") && contains(ascii160, "> simulación") &&
              contains(ascii160, ". recolección") && contains(ascii160, "MPI distribuido -> Secuencial"),
              "ASCII: iconos de texto\n" + joined(ascii160));
    }
    // Below 80x24 the screen asks for a bigger terminal and keeps its frame.
    for (const auto& [columns, rows] : std::vector<std::pair<int, int>>{{79, 30}, {100, 20}, {60, 18}}) {
        const auto name = "pequeño " + std::to_string(columns) + "x" + std::to_string(rows);
        const auto lines = render(cases()[2].input, columns, rows, fancy);
        checkFrame(lines, columns, rows, name, false);
        check(contains(lines, "Agranda la terminal"), name + ": aviso\n" + joined(lines));
    }
    // CONWAY_PROGRESS=0: no bar, and it says why.
    {
        auto c = cases()[0];
        c.input.progressEnabled = false;
        const auto lines = render(c.input, 100, 30, fancy);
        check(contains(lines, "avance desactivado con CONWAY_PROGRESS=0") && !contains(lines, "(50/200 gen)"),
              "sin aviso por generación\n" + joined(lines));
    }
    // Many rounds collapse into a summary line instead of overflowing.
    {
        auto c = cases()[2];
        for (int r = 3; r < 30; ++r) c.input.live.rounds.push_back({false, r, r % 2 == 1, {}, {}});
        const auto lines = render(c.input, 80, 24, fancy);
        checkFrame(lines, 80, 24, "muchas rondas", false);
        check(contains(lines, "▶ Ronda 2/30"), "resumen de rondas\n" + joined(lines));
    }
}

} // namespace

int main() {
    testTheme();
    testEstimate();
    testSlowest();
    testNodesMessage();
    testScreens();
    if (failures) {
        std::cerr << failures << " comprobaciones fallidas\n";
        return 1;
    }
    std::cout << "cluster_run_view: OK\n";
}
