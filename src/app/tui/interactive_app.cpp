#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

InteractiveApp::InteractiveApp(ftxui::ScreenInteractive& screen, DifferentialOutputBuffer& output,
                   ExperimentExecution::Backend backend, std::unique_ptr<DidacticController> didactic)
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

InteractiveApp::~InteractiveApp() {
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

Element InteractiveApp::Render() {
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

ftxui::Component InteractiveApp::ActiveChild() {
    return activeComponent();
}

void InteractiveApp::schedulePlaybackTick(std::chrono::milliseconds delay) {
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

ftxui::Component InteractiveApp::makeMenu(
        std::vector<std::string>& items,
        int& selection,
        std::function<void()> onEnter,
        std::function<void()> onChange) {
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

ftxui::Component InteractiveApp::activeComponent() const {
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

void InteractiveApp::selectMain() {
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

Element InteractiveApp::renderMain() {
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

Element InteractiveApp::renderInput(std::string title, const ftxui::Component& input, std::string hint) {
    return panel(std::move(title),
        ftxui::vbox({
            ftxui::text(std::move(hint)),
            input->Render() | ftxui::border,
            ftxui::text(state_.page==Page::PathInput?"Enter valida la ruta · Esc cancela":"Enter confirma · Esc cancela"),
        }));
}

void InteractiveApp::requestExit() {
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

std::size_t InteractiveApp::retainedUiPayload() const {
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

std::string InteractiveApp::speedLabel(double s) const {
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

}  // namespace conway::app
