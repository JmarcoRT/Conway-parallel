#include "local_run_view.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <numeric>
#include <sstream>
#include <thread>

namespace conway::app {

void MachineMonitor::sample() {
    const auto now = std::chrono::steady_clock::now();
    if (last_ != std::chrono::steady_clock::time_point{} && now - last_ < std::chrono::seconds(1)) return;
    last_ = now;
    std::ifstream stat("/proc/stat");
    std::vector<Times> current;
    for (std::string line; std::getline(stat, line);) {
        if (line.rfind("cpu", 0) != 0 || line.size() < 4 || line[3] == ' ') continue;
        std::istringstream fields(line);
        std::string name;
        fields >> name;
        std::array<unsigned long long, 8> t{};
        for (auto& value : t) fields >> value;
        const auto total = std::accumulate(t.begin(), t.end(), 0ULL);
        current.push_back({total - t[3] - t[4], total});  // Without idle and I/O wait.
    }
    if (current.size() == previous_.size()) {
        threads_.assign(current.size(), 0);
        for (std::size_t i = 0; i < current.size(); ++i) {
            const auto total = current[i].total - previous_[i].total;
            if (total) threads_[i] = static_cast<double>(current[i].busy - previous_[i].busy) / total;
        }
    }
    previous_ = std::move(current);
    std::ifstream memory("/proc/meminfo");
    double total = 0, available = 0;
    for (std::string key; memory >> key;) {
        double kib = 0;
        memory >> kib;
        if (key == "MemTotal:") total = kib;
        if (key == "MemAvailable:") available = kib;
        memory.ignore(256, '\n');
    }
    totalGiB_ = total / (1024 * 1024);
    usedGiB_ = (total - available) / (1024 * 1024);
}

namespace {

using namespace ftxui;
using namespace ui::theme;

std::string grouped(std::uint64_t value) {
    auto digits = std::to_string(value);
    for (int at = static_cast<int>(digits.size()) - 3; at > 0; at -= 3) digits.insert(at, " ");
    return digits;
}

std::string fixed(double value, int decimals) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.*f", decimals, value);
    return buffer;
}

std::string counted(std::int64_t count, const std::string& singular) {
    return std::to_string(count) + " " + singular + (count == 1 ? "" : "s");
}

std::string engineName(const ExecutionConfiguration& c) {
    if (c.engine == Engine::Sequential) return "Secuencial";
    if (c.engine == Engine::CUDA) return "CUDA " + std::to_string(c.cudaBlock->x) + "×" + std::to_string(c.cudaBlock->y);
    if (c.isHybrid()) return "MPI+OpenMP " + std::to_string(*c.requestedProcesses) + "×" + std::to_string(*c.requestedThreads);
    if (c.engine == Engine::OpenMP) return "OpenMP " + counted(*c.requestedThreads, "hilo");
    return "MPI " + (*c.requestedProcesses == 1 ? "1 proceso" : std::to_string(*c.requestedProcesses) + " procesos");
}

std::vector<std::string> howItWorks(const LocalBenchmarkView& view, const ExecutionConfiguration& c) {
    const auto cells = static_cast<std::uint64_t>(view.width) * view.height;
    const auto rows = [&](std::int64_t parts) { return grouped(view.height / std::max<std::int64_t>(1, parts)); };
    if (c.engine == Engine::Sequential)
        return {"Un solo hilo recorre las " + grouped(cells) + " celdas una por una.",
                "Por cada una cuenta sus 8 vecinas y aplica B3/S23. Es la referencia."};
    if (c.engine == Engine::CUDA) {
        const auto threads = static_cast<std::uint64_t>(c.cudaBlock->x) * c.cudaBlock->y;
        return {"La GPU lanza un hilo por celda, en bloques de " + std::to_string(threads) + " hilos.",
                "Unos " + grouped(cells / threads) + " bloques por generación; el tablero vive en su memoria."};
    }
    if (c.isHybrid())
        return {counted(*c.requestedProcesses, "proceso") + " MPI, cada uno con unas " + rows(*c.requestedProcesses) + " filas.",
                "Dentro de cada proceso, " + counted(*c.requestedThreads, "hilo") + " OpenMP comparten el cálculo de sus filas."};
    if (c.engine == Engine::OpenMP)
        return {counted(*c.requestedThreads, "hilo") + " sobre la misma memoria: unas " + rows(*c.requestedThreads) + " filas por hilo.",
                "Al final de cada generación esperan en una barrera."};
    if (*c.requestedProcesses == 1)
        return {"Un solo proceso MPI calcula las " + grouped(view.height) + " filas.",
                "Sirve para ver cuánto cuesta MPI sin repartir el trabajo."};
    return {counted(*c.requestedProcesses, "proceso") + " con memoria separada: unas " + rows(*c.requestedProcesses) + " filas cada uno.",
            "En cada generación intercambian sus filas de borde (halos)."};
}

int attemptsOf(const LocalBenchmarkView& view, const ExecutionConfiguration& c) {
    // Each MPI repetition starts fresh processes and warms them up again.
    return c.engine == Engine::MPI ? view.repetitions * (view.warmups + 1) : view.warmups + view.repetitions;
}

std::vector<double> timesOf(const LocalBenchmarkView& view, std::size_t configuration, bool measuredOnly) {
    std::vector<double> times;
    for (const auto& record : view.records)
        if (record.configuration == configuration && !(measuredOnly && record.warmup))
            times.push_back(record.milliseconds);
    return times;
}

std::optional<double> typicalOf(const LocalBenchmarkView& view, std::size_t configuration) {
    auto times = timesOf(view, configuration, true);
    if (times.empty()) times = timesOf(view, configuration, false);
    if (times.empty()) return std::nullopt;
    std::sort(times.begin(), times.end());
    return (times[(times.size() - 1) / 2] + times[times.size() / 2]) / 2;
}

double elapsedMs(std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
}

std::optional<double> sequentialMs(const LocalRunInput& in) {
    const auto& view = in.live;
    if (view.referenceMs) return view.referenceMs;
    if (view.current && !view.current->configuration && view.generationsDone)
        return elapsedMs(view.current->started, in.now) * view.generations / view.generationsDone;
    return std::nullopt;
}

// Before an engine has run, a rough share of the sequential time.
std::optional<double> expectedMs(const LocalRunInput& in, std::size_t configuration) {
    if (const auto measured = typicalOf(in.live, configuration)) return measured;
    const auto sequential = sequentialMs(in);
    if (!sequential) return std::nullopt;
    const auto& c = in.live.configurations[configuration];
    if (c.engine == Engine::Sequential) return sequential;
    if (c.engine == Engine::CUDA) return *sequential / 30;
    const double cores = std::max(1u, std::thread::hardware_concurrency());
    const double workers = static_cast<double>(c.requestedProcesses.value_or(1)) * c.requestedThreads.value_or(1);
    return *sequential / std::max(1.0, std::min(workers, cores) * 0.6);
}

struct Progress {
    double fraction{};
    bool counted{};  // From the generation counter; otherwise a time estimate.
};

std::optional<Progress> currentProgress(const LocalRunInput& in) {
    const auto& view = in.live;
    if (!view.current) return std::nullopt;
    if (view.generationsDone)
        return Progress{static_cast<double>(view.generationsDone) / view.generations, true};
    if (view.current->phase != LocalPhase::Computing || !view.current->configuration) return std::nullopt;
    const auto expected = expectedMs(in, *view.current->configuration);
    if (!expected || *expected <= 0) return std::nullopt;
    return Progress{std::min(0.99, elapsedMs(view.current->phaseStarted, in.now) / *expected), false};
}

std::optional<double> remainingMs(const LocalRunInput& in) {
    const auto& view = in.live;
    if (view.configurations.empty()) return std::nullopt;
    double remaining = 0;
    if (!view.referenceMs) {
        const auto sequential = sequentialMs(in);
        if (!sequential) return std::nullopt;
        if (!view.current) remaining += *sequential;
    }
    for (std::size_t i = 0; i < view.configurations.size(); ++i) {
        const auto expected = expectedMs(in, i);
        if (!expected) return std::nullopt;
        int pending = attemptsOf(view, view.configurations[i]) - static_cast<int>(timesOf(view, i, false).size());
        if (view.current && view.current->configuration == i) --pending;
        remaining += *expected * std::max(0, pending);
    }
    if (view.current) {
        const auto expected = view.current->configuration ? expectedMs(in, *view.current->configuration)
                                                          : sequentialMs(in);
        if (expected) remaining += std::max(0.0, *expected - elapsedMs(view.current->started, in.now));
    }
    return remaining;
}

Element section(const std::string& title, Elements rows, const Theme& theme, bool boxed = true) {
    if (!boxed) return vbox(std::move(rows));
    if (theme.ascii) {
        rows.insert(rows.begin(), text("-- " + title + " --") | style(Tone::Title, theme));
        return vbox(std::move(rows));
    }
    return window(text(" " + title + " ") | style(Tone::Title, theme), vbox(std::move(rows)));
}

Element progressBar(double fraction, std::size_t cells, Tone tone, const std::string& label, const Theme& theme) {
    return hbox({bar(fraction, cells, tone, theme), text(" " + fixed(100 * fraction, 0) + " % ") | bold,
                 text(label) | style(Tone::Muted, theme)});
}

Elements header(const LocalRunInput& in, std::size_t columns, const Theme& theme) {
    const auto& view = in.live;
    Elements rows;
    rows.push_back(text(in.preparing || view.configurations.empty() ? "Preparando entrada" : "Ejecutando benchmark") |
                   style(Tone::Title, theme));
    if (view.configurations.empty()) {
        rows.push_back(text("Generando el tablero y comprobando los motores…") | style(Tone::Muted, theme));
        return rows;
    }
    const auto cells = static_cast<std::uint64_t>(view.width) * view.height;
    rows.push_back(text(grouped(view.width) + " × " + grouped(view.height) + " = " + grouped(cells) + " celdas · " +
                        grouped(view.generations) + " generaciones · intento " +
                        std::to_string(std::min(in.attemptsDone + 1, in.attemptsTotal)) + " de " +
                        std::to_string(in.attemptsTotal)));
    const auto elapsed = elapsedMs(view.started, in.now);
    const auto remaining = remainingMs(in);
    rows.push_back(text("Transcurrido " + duration(elapsed) +
                        (remaining ? " · faltan ~" + duration(*remaining) : " · calculando cuánto falta…")));
    const double total = remaining ? elapsed / std::max(1.0, elapsed + *remaining) : 0;
    rows.push_back(progressBar(total, std::clamp<std::size_t>(columns - 20, 10, 100), Tone::Ok, "total", theme));
    return rows;
}

Element nowSection(const LocalRunInput& in, std::size_t columns, bool explain, bool boxed, const Theme& theme) {
    const auto& view = in.live;
    Elements rows;
    if (!view.current) {
        rows.push_back(text("Comprobando el resultado contra la referencia secuencial…") | style(Tone::Muted, theme));
        rows.push_back(text(" "));
    } else {
        const auto& attempt = *view.current;
        const auto engine = attempt.configuration ? view.configurations[*attempt.configuration]
                                                  : ExecutionConfiguration{Engine::Sequential, {}, {}};
        const std::string role = !attempt.configuration ? "referencia para comprobar los demás" :
            attempt.warmup ? "calentamiento (no cuenta)" :
            "ronda " + std::to_string(attempt.round + 1) + " de " + std::to_string(view.repetitions);
        rows.push_back(hbox({text(icon(Status::Running, theme) + " " + engineName(engine)) | style(Tone::Title, theme),
                             text(" · " + role)}));
        const char* phase = attempt.phase == LocalPhase::StartingProcesses ? "Arrancando los procesos MPI…" :
            attempt.phase == LocalPhase::Loading ? "Repartiendo el tablero entre los procesos…" :
            attempt.phase == LocalPhase::Collecting ? "Reuniendo el tablero final para comprobarlo…" : nullptr;
        const auto progress = currentProgress(in);
        const auto cells = std::clamp<std::size_t>(columns - 44, 10, 60);
        if (phase) rows.push_back(text(phase));
        else if (progress && progress->counted) {
            const auto running = elapsedMs(attempt.phaseStarted, in.now);
            const double rate = running > 0 ? static_cast<double>(view.width) * view.height * view.generationsDone / running / 1e6 : 0;
            rows.push_back(progressBar(progress->fraction, cells, Tone::Title,
                "gen " + grouped(view.generationsDone) + " · " + fixed(rate, rate < 10 ? 2 : 0) + " mil M celdas/s", theme));
        } else if (progress)
            rows.push_back(progressBar(progress->fraction, cells, Tone::Title,
                "estimado · " + duration(elapsedMs(attempt.phaseStarted, in.now)), theme));
        else rows.push_back(text("Calculando · " + duration(elapsedMs(attempt.phaseStarted, in.now))));
        if (explain)
            for (const auto& line : howItWorks(view, engine)) rows.push_back(text(line) | style(Tone::Muted, theme));
    }
    return section("AHORA", std::move(rows), theme, boxed);
}

Element raceSection(const LocalRunInput& in, std::size_t columns, bool boxed, const Theme& theme) {
    const auto& view = in.live;
    auto sequential = sequentialMs(in);
    for (std::size_t i = 0; i < view.configurations.size(); ++i)
        if (view.configurations[i].engine == Engine::Sequential)
            if (const auto typical = typicalOf(view, i)) sequential = typical;
    double slowest = sequential.value_or(0);
    for (std::size_t i = 0; i < view.configurations.size(); ++i)
        slowest = std::max(slowest, typicalOf(view, i).value_or(0));
    const std::size_t nameCells = 20, dotCells = 14, timeCells = 11, speedCells = 9;
    const std::size_t used = nameCells + dotCells + timeCells + speedCells + 6;
    const std::size_t barCells = columns > used + 6 ? std::min<std::size_t>(columns - used, 60) : 0;
    const auto cell = [](std::string value, std::size_t size_) {
        return text(std::move(value)) | size(WIDTH, EQUAL, static_cast<int>(size_));
    };
    Elements rows{hbox({cell("Motor", nameCells), cell("Intentos", dotCells), cell("Tiempo", timeCells),
                        cell("vs Sec.", speedCells), text(barCells >= 25 ? "Duración (menos es mejor)" : barCells ? "Duración" : "")}) |
                  style(Tone::Muted, theme)};
    for (std::size_t i = 0; i < view.configurations.size(); ++i) {
        const auto& c = view.configurations[i];
        const bool current = view.current && view.current->configuration == i;
        const auto done = static_cast<int>(timesOf(view, i, false).size());
        const int total = attemptsOf(view, c);
        std::string dots;
        if (total <= static_cast<int>(dotCells) - 1)
            for (int k = 0; k < total; ++k)
                dots += k < done ? icon(Status::Ok, theme) : current && k == done ? icon(Status::Running, theme)
                                                                                  : icon(Status::Pending, theme);
        else dots = std::to_string(done) + "/" + std::to_string(total);
        if (theme.ascii && total <= static_cast<int>(dotCells) - 1) dots = std::to_string(done) + "/" + std::to_string(total);
        const auto time = typicalOf(view, i);
        const auto speedup = time && sequential && *time > 0 ? std::optional{*sequential / *time} : std::nullopt;
        Elements row{cell(engineName(c), nameCells) | style(current ? Tone::Title : Tone::Normal, theme),
                     cell(dots, dotCells), cell(time ? duration(*time) : "—", timeCells),
                     cell(speedup ? fixed(*speedup, *speedup < 10 ? 2 : 0) + "×" : "—", speedCells) |
                         style(speedup && *speedup > 1.05 ? Tone::Ok : Tone::Normal, theme)};
        if (barCells && time && slowest > 0)
            row.push_back(text(barText(std::max(*time / slowest, 1.0 / barCells), barCells, theme)) |
                          style(current ? Tone::Title : Tone::Ok, theme));
        rows.push_back(hbox(std::move(row)));
    }
    return section("CARRERA DE MOTORES", std::move(rows), theme, boxed);
}

Element machineSection(const MachineMonitor& machine, std::size_t columns, bool boxed, const Theme& theme) {
    static const std::array<const char*, 8> levels{"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
    const auto& threads = machine.threads();
    Elements rows;
    if (threads.empty()) rows.push_back(text("Midiendo el uso del procesador…") | style(Tone::Muted, theme));
    else {
        const double mean = std::accumulate(threads.begin(), threads.end(), 0.0) / threads.size();
        Elements columnsOfUse{text("Hilos  ")};
        const std::size_t each = columns > threads.size() * 3 + 40 ? 2 : 1;
        for (const auto busy : threads) {
            const auto level = static_cast<std::size_t>(std::clamp(busy, 0.0, 0.999) * levels.size());
            std::string glyph;
            for (std::size_t k = 0; k < each; ++k)
                glyph += theme.ascii ? std::string(1, static_cast<char>('0' + level)) : levels[level];
            columnsOfUse.push_back(text(glyph + " ") | style(busy > 0.7 ? Tone::Ok : busy > 0.2 ? Tone::Title : Tone::Muted, theme));
        }
        columnsOfUse.push_back(text(" " + fixed(100 * mean, 0) + " % de " + std::to_string(threads.size())) | bold);
        rows.push_back(hbox(std::move(columnsOfUse)));
    }
    if (machine.totalGiB() > 0)
        rows.push_back(hbox({text("RAM    "), bar(machine.usedGiB() / machine.totalGiB(), 30, Tone::Title, theme),
                             text(" " + fixed(machine.usedGiB(), 1) + " de " + fixed(machine.totalGiB(), 1) + " GiB")}));
    return section("ESTE EQUIPO", std::move(rows), theme, boxed);
}

std::string fact(const LocalRunInput& in) {
    const auto cells = static_cast<std::uint64_t>(in.live.width) * in.live.height;
    const std::array<std::string, 5> facts{
        "Cada intento evalúa " + grouped(cells * in.live.generations) + " actualizaciones de celda.",
        "El tiempo medido excluye crear el tablero y comprobar el resultado.",
        "Cada resultado se compara celda por celda con la referencia secuencial.",
        "Los calentamientos preparan caché y frecuencia; no entran en las estadísticas.",
        "Evita usar otros programas pesados: compiten por los mismos núcleos y memoria."};
    const auto seconds = static_cast<std::size_t>(std::max(0.0, elapsedMs(in.live.started, in.now) / 1000));
    return facts[(seconds / 8) % facts.size()];
}

}

ftxui::Element renderLocalRun(const LocalRunInput& input, const MachineMonitor& machine, int width, int height,
                              const ui::theme::Theme& theme) {
    const auto columns = static_cast<std::size_t>(std::max(40, width - 2));
    auto rows = header(input, columns, theme);
    if (input.live.configurations.empty()) return vbox(std::move(rows));
    const int engines = static_cast<int>(input.live.configurations.size());
    // Boxes cost two rows each; a short terminal keeps every engine instead.
    const bool boxed = height >= static_cast<int>(rows.size()) + 4 + engines + 3;
    int left = height - static_cast<int>(rows.size()) - (boxed ? 4 + engines + 3 : 2 + engines + 1);
    const bool explain = boxed && left >= 2;
    if (explain) left -= 2;
    rows.push_back(nowSection(input, columns, explain, boxed, theme));
    rows.push_back(raceSection(input, columns, boxed, theme));
    if (left >= 2) {
        const bool framed = left >= 4;
        rows.push_back(machineSection(machine, columns, framed, theme));
        left -= framed ? 4 : 2;
    }
    if (left >= 2) {
        rows.push_back(text(" "));
        rows.push_back(paragraph("¿Sabías? " + fact(input)) | style(Tone::Muted, theme));
    }
    return vbox(std::move(rows));
}

}
