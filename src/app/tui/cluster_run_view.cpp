#include "app/tui/cluster_run_view.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>

namespace conway::app {
namespace {

using namespace ui::theme;

// One screen line: plain text segments with a tone each, and a priority used
// to drop secondary lines when the height is short (lower goes first).
struct Segment {
    std::string text;
    Tone tone{Tone::Normal};
};
struct Line {
    std::vector<Segment> segments;
    int priority{};
};
enum Priority { Optional = 0, Detail = 1, Useful = 2, Essential = 3 };

std::string percent(double fraction) {
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%3.0f %%", std::clamp(fraction, 0.0, 1.0) * 100);
    return buffer;
}

std::string ratio(double value) {
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "%.2fx", value);
    return buffer;
}

std::string milliseconds(double value) {
    char buffer[24];
    std::snprintf(buffer, sizeof buffer, "%.0f ms", value);
    return buffer;
}

std::string stageName(std::string_view stage) {
    if (stage == "reparto") return "reparto";
    if (stage == "simulacion") return "simulación";
    if (stage == "recoleccion") return "recolección";
    if (stage == "listo") return "listo";
    return "";
}

int stageIndex(std::string_view stage) {
    if (stage == "simulacion") return 1;
    if (stage == "recoleccion") return 2;
    if (stage == "listo") return 3;
    return 0;
}

std::string hostOf(const std::vector<ClusterMember>& members, int rank) {
    if (rank >= 0 && static_cast<std::size_t>(rank) < members.size() && !members[rank].hostname.empty())
        return members[rank].hostname;
    return "rank " + std::to_string(rank);
}

std::string ipOf(const std::vector<ClusterMember>& members, int rank) {
    if (rank >= 0 && static_cast<std::size_t>(rank) < members.size()) return members[rank].ip;
    return {};
}

// Typographic signs of the plain text, for terminals without UTF-8.
std::string asciiText(std::string text) {
    static const std::pair<const char*, const char*> table[] = {
        {"·", "-"}, {"×", "x"}, {"→", "->"}, {"…", "~"}, {"«", "\""}, {"»", "\""}, {"—", "-"}};
    for (const auto& [from, to] : table)
        for (std::size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + std::strlen(to)))
            text.replace(at, std::strlen(from), to);
    return text;
}

std::string pad(std::string text, std::size_t columns, const Theme& theme) {
    text = clip(text, columns, theme);
    const auto used = ui::theme::width(text);
    if (used < columns) text.append(columns - used, ' ');
    return text;
}

class Builder {
public:
    Builder(const ClusterRunInput& input, Layout layout, int width, const Theme& theme)
        : in_(input), layout_(layout), width_(static_cast<std::size_t>(std::max(1, width))), theme_(theme) {
        const auto& live = in_.live;
        if (live.current && live.current->engine == LiveEngine::MPI && !in_.progress.nodes.empty() &&
            in_.progress.benchId == live.current->mpiId && live.current->mpiId != 0)
            rank0_ = &in_.progress.nodes.front();
    }

    std::vector<Line> main() {
        std::vector<Line> lines;
        header(lines);
        alerts(lines);
        rounds(lines);
        engine(lines);
        if (layout_ == Layout::Compact) slowestLine(lines);
        partials(lines);
        return lines;
    }

    std::vector<Line> nodes() {
        std::vector<Line> lines;
        nodeTable(lines);
        return lines;
    }

private:
    void add(std::vector<Line>& lines, int priority, std::vector<Segment> segments) {
        if (theme_.ascii)
            for (auto& segment : segments) segment.text = asciiText(segment.text);
        lines.push_back({std::move(segments), priority});
    }
    void status(std::vector<Line>& lines, int priority, Status s, std::string text) {
        add(lines, priority, {{icon(s, theme_) + " " + text, toneOf(s)}});
    }

    void header(std::vector<Line>& lines) {
        const auto& plan = in_.live.plan;
        add(lines, Essential, {{"Tablero " + std::to_string(plan.width) + "×" + std::to_string(plan.height) + " · " +
                                    std::to_string(plan.generations) + " generaciones · P=" +
                                    std::to_string(plan.processes) +
                                    (in_.attemptsTotal ? " · intento " + std::to_string(std::min(in_.attemptsDone + 1, in_.attemptsTotal)) +
                                         "/" + std::to_string(in_.attemptsTotal) : std::string()), Tone::Title}});
        const auto estimate = estimateRemaining(in_.live, in_.now, rank0_ && rank0_->done ? *rank0_->done : 0,
                                                rank0_ && rank0_->total ? *rank0_->total : 0);
        std::string time = "Transcurrido " + duration(estimate.elapsedMs);
        if (in_.live.finished) time += " · completado";
        else {
            time += " · total estimado ~" + duration(estimate.totalMs) + " · faltan ~" + duration(estimate.remainingMs);
            if (!estimate.measured) time += " (fórmula inicial)";
        }
        add(lines, Essential, {{time, Tone::Normal}});
    }

    void alerts(std::vector<Line>& lines) {
        if (!in_.groupError.empty()) {
            status(lines, Essential, Status::Error, "Grupo MPI perdido: " + in_.groupError);
            add(lines, Essential, {{"  La app sigue abierta; Esc vuelve al lobby. Diagnóstico en el cliente: "
                                    "ss -tni · python3 scripts/cluster/cluster.py netcheck <IP del servidor>",
                                    Tone::Muted}});
        }
        if (in_.cancel == ClusterRunInput::Cancel::Asking) {
            status(lines, Essential, Status::Warning, "¿Cancelar el benchmark? [S]í / [N]o");
        } else if (in_.cancel == ClusterRunInput::Cancel::Waiting) {
            status(lines, Essential, Status::Warning, "Cancelando: esperando a que termine el intento en curso, faltan ~" +
                                                          duration(currentRemaining()) + ".");
            add(lines, Essential, {{"  Esc otra vez cierra el grupo de inmediato.", Tone::Warning}});
        }
        // A node that has not advanced for the threshold (MTU, firewall, lost route).
        if (in_.live.current && in_.live.current->engine == LiveEngine::MPI && rank0_) {
            for (const auto& node : in_.progress.nodes) {
                if (!node.reported() || node.stage == "listo" || !node.stalledS ||
                    *node.stalledS < in_.progress.stallThresholdS) continue;
                const auto ip = ipOf(in_.members, node.rank);
                status(lines, Essential, Status::Warning, hostOf(in_.members, node.rank) + " sin avance hace " +
                       duration(*node.stalledS * 1000) + " en «" + stageName(node.stage) + "».");
                add(lines, Useful, {{"  Comprueba: ss -tni dst " + (ip.empty() ? std::string("<IP>") : ip) +
                                         " · python3 scripts/cluster/cluster.py netcheck " +
                                         (ip.empty() ? std::string("<IP>") : ip) + " (MTU, sección 4.2)",
                                     Tone::Muted}});
            }
        }
        if (in_.live.finished) status(lines, Essential, Status::Ok, "Benchmark completado.");
    }

    double currentRemaining() const { return currentAttemptRemaining(); }

    double currentAttemptRemaining() const {
        const auto& live = in_.live;
        if (!live.current) return 0;
        // Averages must come from measured attempts: rebuild them from the real rounds.
        double seq = 0, mpi = 0; int ns = 0, nm = 0;
        for (const auto& round : live.rounds) {
            if (round.sequentialMs) { seq += *round.sequentialMs; ++ns; }
            if (round.mpiMs) { mpi += *round.mpiMs; ++nm; }
        }
        if (live.referenceMs) { seq += *live.referenceMs; ++ns; }
        const bool isMpi = live.current->engine == LiveEngine::MPI;
        const double expected = isMpi ? (nm ? mpi / nm : estimatedMpiMs(live.plan, live.overheadMs))
                                      : (ns ? seq / ns : estimatedSequentialMs(live.plan));
        const double running = std::chrono::duration<double, std::milli>(in_.now - live.current->started).count();
        double left = std::max(0.0, expected - running);
        const std::uint64_t done = isMpi ? (rank0_ && rank0_->done ? *rank0_->done : 0) : live.sequentialGenerations;
        const std::uint64_t total = isMpi ? (rank0_ && rank0_->total ? *rank0_->total : 0)
                                          : static_cast<std::uint64_t>(live.plan.generations);
        if (done > 0 && total > 0 && done < total) {
            const double byProgress = running * (static_cast<double>(total) / static_cast<double>(done) - 1);
            left = isMpi ? std::max(left, byProgress) : byProgress;
        }
        return left;
    }

    void rounds(std::vector<Line>& lines) {
        const auto& live = in_.live;
        std::vector<Segment> tokens;
        const auto state = [&](bool done, bool current) {
            return done ? Status::Ok : current ? Status::Running : Status::Pending;
        };
        const bool referenceCurrent = live.current && live.current->engine == LiveEngine::Reference;
        tokens.push_back({"Referencia " + icon(state(live.referenceMs.has_value(), referenceCurrent), theme_),
                          toneOf(state(live.referenceMs.has_value(), referenceCurrent))});
        int warmups = 0;
        for (const auto& round : live.rounds) warmups += round.warmup;
        std::size_t currentRound = live.rounds.size();
        if (live.current && !referenceCurrent) currentRound = live.current->round;
        for (std::size_t i = 0; i < live.rounds.size(); ++i) {
            const auto& round = live.rounds[i];
            const auto s = state(round.done(), i == currentRound);
            const auto name = round.warmup ? (warmups > 1 ? "Calentamiento " + std::to_string(round.index + 1)
                                                          : std::string("Calentamiento"))
                                           : "Ronda " + std::to_string(round.index + 1);
            tokens.push_back({name + " " + icon(s, theme_), toneOf(s)});
        }
        std::size_t total = 0;
        for (const auto& token : tokens) total += ui::theme::width(token.text) + 3;
        if (total <= width_) {
            std::vector<Segment> line;
            for (std::size_t i = 0; i < tokens.size(); ++i) {
                if (i) line.push_back({"   ", Tone::Normal});
                line.push_back(tokens[i]);
            }
            add(lines, Essential, std::move(line));
        } else {
            // Too many rounds for one line: a summary keeps every fact.
            int measured = 0, done = 0;
            for (const auto& round : live.rounds) if (!round.warmup) { ++measured; done += round.done(); }
            std::string text;
            if (currentRound < live.rounds.size()) {
                const auto& round = live.rounds[currentRound];
                text = round.warmup ? "Calentamiento " + std::to_string(round.index + 1) + "/" + std::to_string(warmups)
                                    : "Ronda " + std::to_string(round.index + 1) + "/" + std::to_string(measured);
                text = icon(Status::Running, theme_) + " " + text;
            } else if (referenceCurrent) text = icon(Status::Running, theme_) + " Referencia";
            else text = icon(Status::Ok, theme_) + " Rondas";
            text += " · " + std::to_string(done) + "/" + std::to_string(measured) + " rondas completadas";
            add(lines, Essential, {{text, Tone::Title}});
        }
        if (live.plan.estimatedSequential) {
            add(lines, Useful, {{"Tablero gigante: solo se ejecuta el clúster; el secuencial es estimado.", Tone::Muted}});
        } else if (live.current && !referenceCurrent && currentRound < live.rounds.size()) {
            const auto& round = live.rounds[currentRound];
            const std::string first = round.mpiFirst ? "MPI distribuido" : "Secuencial";
            const std::string second = round.mpiFirst ? "Secuencial" : "MPI distribuido";
            add(lines, Useful, {{"Orden: " + first + " " + arrow(theme_) + " " + second +
                                     (round.warmup ? " (calentamiento, no cuenta)" : ""), Tone::Muted}});
        } else if (referenceCurrent) {
            add(lines, Useful, {{"Referencia secuencial: resultado correcto para verificar cada intento.", Tone::Muted}});
        }
    }

    void engine(std::vector<Line>& lines) {
        const auto& live = in_.live;
        if (in_.preparing) { status(lines, Essential, Status::Running, "Preparando entrada"); return; }
        if (!live.current) return;
        const std::size_t cells = std::clamp<std::size_t>(width_ > 44 ? width_ - 44 : 8, 8, 40);
        const auto generations = static_cast<std::uint64_t>(live.plan.generations);
        if (live.current->engine != LiveEngine::MPI) {
            const auto name = live.current->engine == LiveEngine::Reference ? "Referencia secuencial" : "Secuencial";
            status(lines, Essential, Status::Running, name);
            if (in_.progressEnabled) {
                const auto done = std::min(live.sequentialGenerations, generations);
                const double fraction = generations ? static_cast<double>(done) / generations : 0;
                add(lines, Essential, {{"  simulación ", Tone::Normal}, {barText(fraction, cells, theme_), Tone::Title},
                                       {" " + percent(fraction) + " (" + std::to_string(done) + "/" +
                                            std::to_string(generations) + " gen)", Tone::Normal}});
            } else add(lines, Useful, {{"  simulación (avance desactivado con CONWAY_PROGRESS=0)", Tone::Muted}});
            return;
        }
        status(lines, Essential, Status::Running, "MPI distribuido (P=" + std::to_string(live.plan.processes) + ")");
        const int current = rank0_ ? stageIndex(rank0_->stage) : 0;
        const auto phase = [&](int index, const char* name) -> Segment {
            const auto s = index < current ? Status::Ok : index == current ? Status::Running : Status::Pending;
            return {icon(s, theme_) + " " + name, toneOf(s)};
        };
        add(lines, Essential, {{"  ", Tone::Normal}, phase(0, "reparto"), {"   ", Tone::Normal},
                               phase(1, "simulación"), {"   ", Tone::Normal}, phase(2, "recolección")});
        if (current == 1 && rank0_ && rank0_->done && rank0_->total && *rank0_->total) {
            const double fraction = static_cast<double>(*rank0_->done) / static_cast<double>(*rank0_->total);
            add(lines, Essential, {{"  simulación ", Tone::Normal}, {barText(fraction, cells, theme_), Tone::Title},
                                   {" " + percent(fraction) + " (" + std::to_string(*rank0_->done) + "/" +
                                        std::to_string(*rank0_->total) + " gen)", Tone::Normal}});
        } else if (current == 1 && !in_.progressEnabled) {
            add(lines, Useful, {{"  simulación (avance desactivado con CONWAY_PROGRESS=0)", Tone::Muted}});
        }
    }

    void slowestLine(std::vector<Line>& lines) {
        if (in_.progress.nodes.empty()) return;
        const auto slow = slowestNode(in_.progress, in_.members);
        const bool any = std::any_of(in_.progress.nodes.begin(), in_.progress.nodes.end(),
                                     [](const auto& n) { return n.computeMs.has_value(); });
        if (!slow.empty()) status(lines, Useful, Status::Warning, "Nodo más lento: " + slow);
        else if (any) status(lines, Detail, Status::Ok, "Nodos equilibrados");
    }

    void partials(std::vector<Line>& lines) {
        const auto& live = in_.live;
        std::vector<const LiveRound*> done;
        for (const auto& round : live.rounds) if (round.done()) done.push_back(&round);
        if (done.empty()) return;
        add(lines, Detail, {{"Resultados parciales", Tone::Title}});
        const std::string sequential = live.plan.estimatedSequential ? "Secuencial estimado " : "Secuencial ";
        const auto describe = [&](const LiveRound& round) {
            const auto speedup = *round.mpiMs > 0 ? *round.sequentialMs / *round.mpiMs : 0;
            return sequential + duration(*round.sequentialMs) + " · MPI " + duration(*round.mpiMs) + " · " +
                   ratio(speedup) + (round.warmup ? " (calentamiento, no cuenta)"
                                                  : " (ronda " + std::to_string(round.index + 1) + ")");
        };
        // The latest round is the most useful; earlier ones are dropped first.
        for (std::size_t i = 0; i < done.size(); ++i) {
            const bool latest = i + 1 == done.size();
            add(lines, latest ? Useful : Optional, {{describe(*done[i]), latest ? Tone::Normal : Tone::Muted}});
        }
    }

    void nodeTable(std::vector<Line>& lines) {
        const auto& nodes = in_.progress.nodes;
        const bool mpiNow = in_.live.current && in_.live.current->engine == LiveEngine::MPI && rank0_;
        add(lines, Essential, {{mpiNow ? "Nodos (en vivo)" : "Nodos (último intento MPI)", Tone::Title}});
        if (nodes.empty()) {
            add(lines, Useful, {{"Sin datos todavía: aparecen durante el primer intento MPI.", Tone::Muted}});
            return;
        }
        double maxTotal = 1;
        for (const auto& node : nodes)
            maxTotal = std::max(maxTotal, node.computeMs.value_or(0) + node.haloMs.value_or(0));
        const std::size_t barCells = width_ >= 90 ? 10 : 6;
        const std::size_t fixed = 3 + 1 + 17 + 1 + 2 * (barCells + 9) + 2;
        const std::size_t nameCells = std::clamp<std::size_t>(width_ > fixed ? width_ - fixed : 6, 6, 20);
        add(lines, Useful, {{pad("#", 3, theme_) + " " + pad("Equipo", nameCells, theme_) + " " + pad("Fase", 17, theme_) +
                                 " " + pad("Cómputo", barCells + 9, theme_) + " " + "Espera de red", Tone::Muted}});
        const auto slow = slowestNode(in_.progress, in_.members);
        for (const auto& node : nodes) {
            const auto host = hostOf(in_.members, node.rank);
            std::vector<Segment> row{{pad(std::to_string(node.rank), 3, theme_) + " ", Tone::Normal},
                                     {pad(host, nameCells, theme_) + " ", host == slow ? Tone::Warning : Tone::Normal}};
            if (!node.reported()) {
                row.push_back({"sin datos (cliente de versión anterior o sin informe)", Tone::Muted});
                add(lines, Useful, std::move(row));
                continue;
            }
            Status s = node.stage == "listo" ? Status::Ok : Status::Running;
            if (node.stalledS && *node.stalledS >= in_.progress.stallThresholdS && node.stage != "listo")
                s = Status::Warning;
            std::string phase = icon(s, theme_) + " " + stageName(node.stage);
            if (node.stage == "simulacion" && node.done && node.total && *node.total)
                phase += " " + std::to_string(*node.done * 100 / *node.total) + "%";
            row.push_back({pad(phase, 17, theme_) + " ", toneOf(s)});
            const auto barFor = [&](std::optional<double> value, Tone tone) {
                row.push_back({barText(value.value_or(0) / maxTotal, barCells, theme_), tone});
                row.push_back({" " + pad(value ? milliseconds(*value) : "—", 8, theme_), Tone::Normal});
            };
            barFor(node.computeMs, Tone::Title);
            row.push_back({" ", Tone::Normal});
            barFor(node.haloMs, Tone::Warning);
            add(lines, Useful, std::move(row));
        }
        if (!slow.empty())
            status(lines, Useful, Status::Warning, "Más lento: " + slow + " (cómputo alto; los demás lo esperan en red)");
        add(lines, Optional, {{"Cómputo: tiempo calculando. Espera de red: halos, incluida la espera al nodo lento.",
                               Tone::Muted}});
    }

    const ClusterRunInput& in_;
    Layout layout_;
    std::size_t width_;
    const Theme& theme_;
    const ClusterNodeProgress* rank0_{};
};

// Drops the lowest-priority lines (latest first) until they fit `height`.
std::vector<Line> fit(std::vector<Line> lines, int height) {
    const auto limit = static_cast<std::size_t>(std::max(1, height));
    for (int priority = Optional; priority <= Essential && lines.size() > limit; ++priority) {
        for (std::size_t i = lines.size(); i-- > 0 && lines.size() > limit;)
            if (lines[i].priority == priority) lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (lines.size() > limit) lines.resize(limit);
    return lines;
}

// Clips a line to `width` columns segment by segment.
std::vector<Segment> clipLine(const std::vector<Segment>& segments, std::size_t width, const Theme& theme) {
    std::vector<Segment> out;
    std::size_t used = 0;
    for (const auto& segment : segments) {
        const auto w = ui::theme::width(segment.text);
        if (used + w <= width) { out.push_back(segment); used += w; continue; }
        if (used < width) out.push_back({clip(segment.text, width - used, theme), segment.tone});
        break;
    }
    return out;
}

ftxui::Element element(const std::vector<Line>& lines, std::size_t width, const Theme& theme) {
    ftxui::Elements rows;
    for (const auto& line : lines) {
        ftxui::Elements parts;
        for (const auto& segment : clipLine(line.segments, width, theme))
            parts.push_back(ftxui::text(segment.text) | style(segment.tone, theme));
        rows.push_back(ftxui::hbox(std::move(parts)));
    }
    return ftxui::vbox(std::move(rows));
}

std::string plain(const Line& line, std::size_t width, const Theme& theme) {
    std::string text;
    for (const auto& segment : clipLine(line.segments, width, theme)) text += segment.text;
    return text;
}

std::vector<Line> tooSmall(int width, int height, const Theme& theme) {
    (void)width; (void)height;
    return {{{{icon(Status::Warning, theme) + " Agranda la terminal", Tone::Warning}}, Essential},
            {{{std::string("Esta pantalla necesita al menos 80") + (theme.ascii ? "x" : "×") + "24 caracteres.",
               Tone::Normal}}, Essential},
            {{{"El benchmark sigue en marcha; Esc pide confirmación para cancelarlo.", Tone::Muted}}, Useful}};
}

}

std::string slowestNode(const ClusterProgress& progress, const std::vector<ClusterMember>& members) {
    // Compute per generation: reports arrive at different times (rank 0 every
    // 0.5 s, clients with the 2 s heartbeat), so cumulative values are not comparable.
    std::vector<std::pair<double, int>> compute;
    for (const auto& node : progress.nodes)
        if (node.computeMs && node.done && *node.done > 0)
            compute.push_back({*node.computeMs / static_cast<double>(*node.done), node.rank});
    if (compute.size() < 2) return {};
    std::sort(compute.begin(), compute.end());
    const auto slowest = compute.back();
    std::vector<double> rest;
    for (std::size_t i = 0; i + 1 < compute.size(); ++i) rest.push_back(compute[i].first);
    const double median = rest.size() % 2 ? rest[rest.size() / 2] : (rest[rest.size() / 2 - 1] + rest[rest.size() / 2]) / 2;
    if (median <= 0 || slowest.first < median * 1.15) return {};
    return hostOf(members, slowest.second);
}

std::vector<std::string> clusterRunLines(const ClusterRunInput& input, Layout layout, int width, int height,
                                         const Theme& theme) {
    std::vector<std::string> out;
    if (layout == Layout::TooSmall) {
        for (const auto& line : fit(tooSmall(width, height, theme), height))
            out.push_back(plain(line, static_cast<std::size_t>(std::max(1, width)), theme));
        return out;
    }
    if (layout == Layout::Wide) {
        const int left = std::clamp(width / 2, 1, 80), right = width - left - 3;
        Builder main(input, layout, left, theme), nodes(input, layout, right, theme);
        const auto a = fit(main.main(), height), b = fit(nodes.nodes(), height);
        for (std::size_t i = 0; i < std::max(a.size(), b.size()); ++i) {
            std::string line = i < a.size() ? plain(a[i], static_cast<std::size_t>(left), theme) : "";
            line = pad(line, static_cast<std::size_t>(left), theme) + " │ ";
            if (i < b.size()) line += plain(b[i], static_cast<std::size_t>(right), theme);
            out.push_back(line);
        }
        return out;
    }
    Builder builder(input, layout, width, theme);
    auto lines = builder.main();
    if (layout == Layout::Normal) {
        lines.push_back({{{"", Tone::Normal}}, Detail});
        for (auto& line : builder.nodes()) lines.push_back(std::move(line));
    }
    for (const auto& line : fit(std::move(lines), height))
        out.push_back(plain(line, static_cast<std::size_t>(std::max(1, width)), theme));
    return out;
}

ftxui::Element renderClusterRun(const ClusterRunInput& input, Layout layout, int width, int height, const Theme& theme) {
    const auto columns = static_cast<std::size_t>(std::max(1, width));
    if (layout == Layout::TooSmall) return element(fit(tooSmall(width, height, theme), height), columns, theme);
    if (layout == Layout::Wide) {
        const int left = std::clamp(width / 2, 1, 80), right = std::max(1, width - left - 3);
        Builder main(input, layout, left, theme), nodes(input, layout, right, theme);
        return ftxui::hbox({element(fit(main.main(), height), static_cast<std::size_t>(left), theme) |
                                ftxui::size(ftxui::WIDTH, ftxui::EQUAL, left),
                            ftxui::text(" "), ftxui::separator(), ftxui::text(" "),
                            element(fit(nodes.nodes(), height), static_cast<std::size_t>(right), theme) | ftxui::flex});
    }
    Builder builder(input, layout, width, theme);
    auto lines = builder.main();
    if (layout == Layout::Normal) {
        lines.push_back({{{"", Tone::Normal}}, Detail});
        for (auto& line : builder.nodes()) lines.push_back(std::move(line));
    }
    return element(fit(std::move(lines), height), columns, theme);
}

}
