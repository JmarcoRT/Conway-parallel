#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

// Each handler returns std::nullopt when the event is not its own. The order matters.
bool InteractiveApp::OnEvent(Event event) {
    if(state_.page==Page::Main && (event==Event::Tab || event==Event::TabReverse))return mainMenu_->OnEvent(event==Event::Tab?Event::ArrowDown:Event::ArrowUp);
    if (event == Event::Custom) return handleRefresh();
    if (state_.page == Page::Cluster) return handleClusterEvent(event);
    if (state_.page == Page::ClusterDidactic) return handleClusterDidactic(event);
    if (const auto handled = handleClusterBenchmarkEvent(event)) return *handled;
    if (state_.page == Page::CudaDidactic) return handleCudaDidacticEvent(event);
    if (state_.page == Page::Simulation) {
        if (const auto handled = handleSimulationEvent(event)) return *handled;
    }
    if (const auto handled = handleResultEvent(event)) return *handled;
    if (state_.page == Page::Didactic && state_.didactic && state_.didactic->usesMPI()) {
        if (const auto handled = handleMPIDidacticEvent(event)) return *handled;
    }
    if (state_.page == Page::Patterns) {
        if (const auto handled = handlePatternEvent(event)) return *handled;
    }
    if (const auto handled = handleViewEvent(event)) return *handled;
    if (event == Event::Escape) {
        goBack();
        return true;
    }
    if (state_.page == Page::Patterns && handlePatternNavigationBoundary(event)) return true;
    if (event.is_character() && handleShortcut(event.character())) return true;
    if (state_.page == Page::Didactic) {
        if (const auto handled = handleDidacticEvent(event)) return *handled;
    }
    if (const auto handled = handleInputSubmit(event)) return *handled;
    return activeComponent()->OnEvent(event);
}

std::optional<bool> InteractiveApp::handleViewEvent(const Event& event) {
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
    return std::nullopt;
}

std::optional<bool> InteractiveApp::handleInputSubmit(const Event& event) {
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
    return std::nullopt;
}

bool InteractiveApp::handleShortcut(const std::string& key) {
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

void InteractiveApp::goBack() {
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

std::string InteractiveApp::footerText() const {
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
            case Page::BenchmarkResults: return "←→ vistas · ↑↓ desplazar · E CSV · Esc volver";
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
            ? ((showingComparisonSamples() || showingComparisonMethod() || showingScalingSamples() || showingScalingMethod())?"←→ pestañas   D detalles   ↑↓ desplazar   E CSV   Esc configuración":"←→ Resumen/Muestras/Método · ↑↓ desplazar · E CSV · Esc configuración")
            : "↑↓ desplazar · Esc configuración";
        case Page::ComparisonConfig:
        case Page::BenchmarkScaling: return "Tab/Mayús+Tab campos · Enter activar · Esc volver a Benchmark";
        case Page::BenchmarkResults: return (showingComparison() || showingScaling())
            ? ((showingComparisonSamples() || showingComparisonMethod() || showingScalingSamples() || showingScalingMethod())?"←→ pestañas   D detalles   ↑↓ desplazar   E CSV   Esc Benchmark":"←→ Resumen/Muestras/Método · ↑↓ desplazar · E CSV · Esc Benchmark")
            : "↑↓ desplazar · Esc volver a Benchmark";
        case Page::Benchmark: return "Esc volver a Benchmark · estados equivalentes";
        case Page::Didactic: return "T tableros/hilos · Flechas mover · N etapa en pausa · Esp pausa · R · +/- · M motor · Esc";
    }
    return {};
}

}
