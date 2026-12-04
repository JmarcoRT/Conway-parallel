#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

void InteractiveApp::selectBenchmarkOption() {
    switch (state_.benchmarkSelection) {
        case 0: state_.page = Page::ComparisonConfig; break;
        case 1: state_.page = Page::BenchmarkScaling; break;
        case 2: state_.page = Page::BenchmarkResults; break;
        default: break;
    }
}

void InteractiveApp::startBenchmark() {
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

void InteractiveApp::receiveBenchmarkResult() {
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

ExperimentExecution& InteractiveApp::experiment() const {
    return *(clusterBenchmarkMode_ ? clusterBenchmark_ : experiment_);
}

void InteractiveApp::exportBenchmark() {
    const auto snapshot = experiment().snapshot();
    if (snapshot.active() || !snapshot.latest) return;
    try {
        const auto& stored = *snapshot.latest;
        const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const auto kind = clusterBenchmarkMode_ ? std::string("benchmark-cluster-") :
            "benchmark-local-" + std::to_string(stored.description.width) + "x" +
                std::to_string(stored.description.height) + "-";
        const auto name = kind + std::to_string(stamp) + "-" + std::to_string(stored.description.id);
        const auto paths = std::visit([&](const auto& result) {
            return exportExperimentCsv(result, stored.context, std::filesystem::current_path() / name);
        }, stored.result);
        const auto folder = paths.samples.parent_path();
        exportMessage_ = "CSV guardados en " + folder.string() +
            (paths.ranks.empty() ? "" : " (con ranks.csv: tiempos por nodo)");
        // The session log lives in bench-diag/; a copy keeps it with the CSV.
        const auto* comparison = std::get_if<ExperimentResult>(&stored.result);
        if (comparison && comparison->study && !comparison->study->diagnosticsLog.empty()) {
            std::error_code error;
            std::filesystem::copy_file(comparison->study->diagnosticsLog, folder / "diagnostico-sesion.log", error);
            if (!error) exportMessage_ += " y diagnostico-sesion.log";
        }
    } catch (const std::exception& error) {
        exportMessage_ = "Error al exportar CSV. " + std::string(error.what());
    }
    resultRow_ = 0;
}

void InteractiveApp::startLocalTicker() {
    runTicker_.request_stop();
    runTicker_ = std::jthread([this, execution = experiment_.get()](std::stop_token token) {
        std::mutex mutex;
        std::condition_variable_any wake;
        std::unique_lock lock(mutex);
        while (!wake.wait_for(lock, token, 500ms, [] { return false; }) && !token.stop_requested()) {
            if (!execution->snapshot().active()) break;
            screen_.PostEvent(Event::Custom);
        }
    });
}

Element InteractiveApp::renderLocalRunScreen(const ExecutionSnapshot& snapshot, bool session) {
    const auto& description = snapshot.description;
    LocalRunInput input;
    input.live = localLive_->snapshot();
    input.preparing = snapshot.phase == ExecutionPhase::Preparing;
    input.attemptsDone = snapshot.completedWork;
    // The last step only summarizes: it is not an attempt.
    input.attemptsTotal = snapshot.totalWork ? snapshot.totalWork - 1 : 0;
    input.now = std::chrono::steady_clock::now();
    machine_.sample();
    const auto theme = ui::theme::current();
    resultRows_ = 1; resultRow_ = 0;
    const std::string title = session ? "RESULTADOS DE LA SESIÓN" :
        !description.scaling ? "COMPARACIÓN DE MOTORES" :
        description.config.scaling.parallelEngine == Engine::CUDA ? "BLOQUES CUDA" :
        description.config.scaling.parallelEngine == Engine::MPI ? "ESCALABILIDAD MPI" : "ESCALABILIDAD OPENMP";
    auto body = ftxui::Make<ui::AllocatedElement>([input, theme, this](int width, int height) {
        return renderLocalRun(input, machine_, width, height, theme);
    });
    return panel(title, std::move(body));
}

std::string InteractiveApp::launchExperiment(bool scaling, ExperimentFormConfig config) {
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
            exportMessage_.clear();
            comparisonTab_ = 0;
            resultRow_ = 0;
            completionDisplayedId_ = 0;
        }
        exportMessage_.clear();
        if (!clusterBenchmarkMode_) {
            localLive_ = std::make_shared<LocalBenchmarkLive>();
            config.comparison.live = config.scaling.live = localLive_;
        }
        if (!experiment().start(scaling, std::move(config), state_.input ? &*state_.input : nullptr,
                                std::filesystem::path(state_.path).filename().string(), bytes))
            return "Ya hay un experimento activo.";
        if (!clusterBenchmarkMode_) startLocalTicker();
        resultRow_ = 0; comparisonTab_=0; scalingTab_=0; comparisonSampleDetails_=false; comparisonMethodDetails_=false; scalingSampleDetails_=false; scalingMethodDetails_=false;
        benchmarkCompletionTimer_.request_stop();
        completionPendingId_=experiment().snapshot().description.id;
        completionDisplayedId_=0;completionUntil_={};
        state_.page = Page::ExperimentExecution;
        return {};
    } catch (const std::exception& error) { return error.what(); }
}

bool InteractiveApp::showingComparison() const {
    const auto snapshot = experiment().snapshot();
    return snapshot.latest && std::holds_alternative<ExperimentResult>(snapshot.latest->result)
        && (state_.page == Page::BenchmarkResults || snapshot.phase == ExecutionPhase::Finished ||
            (snapshot.phase == ExecutionPhase::Error && snapshot.latest->description.id == snapshot.description.id));
}

bool InteractiveApp::showingComparisonSamples() const {
    if (!showingComparison() || static_cast<ComparisonTab>(comparisonTab_) != ComparisonTab::Samples) return false;
    const auto snapshot = experiment().snapshot();
    return std::get<ExperimentResult>(snapshot.latest->result).study.has_value();
}

bool InteractiveApp::showingComparisonMethod() const {
    if (!showingComparison() || static_cast<ComparisonTab>(comparisonTab_) != ComparisonTab::Method) return false;
    const auto snapshot = experiment().snapshot();
    return std::get<ExperimentResult>(snapshot.latest->result).study.has_value();
}

bool InteractiveApp::showingScaling() const {
    const auto snapshot = experiment().snapshot();
    return snapshot.latest && std::holds_alternative<ScalingResult>(snapshot.latest->result)
        && (state_.page == Page::BenchmarkResults || snapshot.phase == ExecutionPhase::Finished ||
            (snapshot.phase == ExecutionPhase::Error && snapshot.latest->description.id == snapshot.description.id));
}

bool InteractiveApp::showingScalingSamples() const {
    return showingScaling() && static_cast<ScalingTab>(scalingTab_)==ScalingTab::Samples;
}

bool InteractiveApp::showingScalingMethod() const {
    return showingScaling() && static_cast<ScalingTab>(scalingTab_)==ScalingTab::Method;
}

// Resolve paragraph heights at the viewport width before yframe computes
// the selected row's position. Otherwise wrapped paragraphs report stale
// heights and the frame can keep showing the first screen.
Element InteractiveApp::resultViewport(std::vector<Element> rows, Element tabs) {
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

Element InteractiveApp::renderScaling(const ExecutionSnapshot& snapshot, bool session) {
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
    if (!exportMessage_.empty())
        rows.push_back(ftxui::paragraph(exportMessage_));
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

Element InteractiveApp::renderComparison(const ExecutionSnapshot& snapshot, bool session) {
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
    if (!exportMessage_.empty())
        rows.push_back(ftxui::paragraph(exportMessage_));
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

bool InteractiveApp::showExperimentCompletion(const ExecutionSnapshot& snapshot) {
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

Element InteractiveApp::renderExperimentProgress(const ExecutionSnapshot& snapshot, bool session) {
    using namespace ftxui;
    if (clusterBenchmarkMode_ && !session && (clusterLive_.snapshot().running || clusterLive_.snapshot().finished))
        return renderClusterRunScreen(snapshot);
    if (!clusterBenchmarkMode_ && snapshot.active() && localLive_)
        return renderLocalRunScreen(snapshot, session);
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

Element InteractiveApp::renderExperiment(bool session) {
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

Element InteractiveApp::renderBenchmarkMenu() {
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

Element InteractiveApp::renderBenchmark() {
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

std::optional<bool> InteractiveApp::handleResultEvent(const Event& event) {
    if ((state_.page == Page::ExperimentExecution || state_.page == Page::BenchmarkResults)
        && !clusterBenchmarkMode_ && (showingComparison() || showingScaling())
        && (event == Event::Character('e') || event == Event::Character('E'))) {
        exportBenchmark();
        return true;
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
    return std::nullopt;
}

}
