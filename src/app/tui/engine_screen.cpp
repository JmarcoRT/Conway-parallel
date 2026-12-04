#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

void InteractiveApp::stopCudaPlayback() {
    if(normalSession_) normalSession_->pause();
    playbackTimer_.request_stop();
    pendingEvents_.fetch_and(~kPlaybackEvent,std::memory_order_acq_rel);
    cudaDidactic_.restartPlaybackClock();
}

void InteractiveApp::scheduleCudaPlayback() {
    const auto delay=std::chrono::milliseconds(static_cast<int>(std::ceil(1000./cudaDidactic_.speed())));
    schedulePlaybackTick(delay);
}

void InteractiveApp::restartCudaPlaybackTimer() {
    playbackTimer_.request_stop();
    pendingEvents_.fetch_and(~kPlaybackEvent,std::memory_order_acq_rel);
    cudaDidactic_.restartPlaybackClock();
    cudaPlaybackTickAt_=std::chrono::steady_clock::now();
    if(normalSession_ && normalSession_->isRunning()) scheduleCudaPlayback();
}

ftxui::Component InteractiveApp::makeMPIInput() {
    ftxui::InputOption option;
    option.multiline = false;
    option.placeholder = "1-1024";
    return ftxui::Input(&state_.mpiDraft, std::move(option));
}

ftxui::Component InteractiveApp::makeThreadInput() {
    ftxui::InputOption option;
    option.multiline = false;
    option.placeholder = "1-64";
    return ftxui::Input(&state_.threadDraft, std::move(option));
}

void InteractiveApp::refreshCuda(core::CudaBlockSize block) {
    auto info=inspectCuda(state_.input?state_.input->width:1,state_.input?state_.input->height:1,block);
    if(!info.available && normalSession_) {info.gpu=state_.cudaInfo.gpu;info.geometry=state_.cudaInfo.geometry;}
    state_.cudaInfo=std::move(info);
}

bool InteractiveApp::isDidacticEngineMenu() const {
    return configReturn_==Page::Didactic || configReturn_==Page::CudaDidactic;
}

void InteractiveApp::openEngines(Page destination) {
    configReturn_=destination;
    if(normalSession_)normalSession_->pause();playbackTimer_.request_stop();
    refreshCuda(state_.cudaBlock);state_.page=Page::Engines;
}

bool InteractiveApp::applyNormalConfiguration(Engine engine,core::CudaBlockSize block) {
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

void InteractiveApp::selectCudaBlock() {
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

void InteractiveApp::startNormal() {
    if(experiment().snapshot().active()) {state_.message="Espera al experimento antes de simular.";return;}
    if(!state_.input) {openCatalog(Page::Simulation);return;}
    try {
        if(state_.engine==Engine::CUDA && !normalSession_) {refreshCuda(state_.cudaBlock);if(!state_.cudaInfo.available) {state_.message="Error: "+state_.cudaInfo.diagnostic;return;}}
        if(!normalSession_)normalSession_=std::make_unique<SimulationSession>(*state_.input,state_.engine,
            defaultMPIOptions(state_.mpiProcesses),[this]{screen_.PostEvent(Event::Custom);},false,state_.cudaBlock);
        normalSession_->pause();state_.page=Page::Simulation;state_.message=normalSession_->error();
    } catch(const std::exception& e) {state_.message="Error al abrir simulación: "+std::string(e.what());}
}

void InteractiveApp::startCudaDidactic() {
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

Element InteractiveApp::renderCudaDidactic() {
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

Element InteractiveApp::renderNormal() {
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

void InteractiveApp::openResources(Page destination) {
    configReturn_=destination;
    if(normalSession_)normalSession_->pause();playbackTimer_.request_stop();
    if(state_.engine==Engine::CUDA) {
        state_.blockSelection=state_.cudaBlock==core::kCudaBlock8x8?0:state_.cudaBlock==core::kCudaBlock16x16?1:2;
        state_.page=Page::CudaBlocks;return;
    }
    if(state_.engine==Engine::MPI) {state_.mpiDraft=std::to_string(state_.mpiProcesses);state_.page=Page::MPIInput;}
    else state_.page=Page::Threads;
}

void InteractiveApp::selectEngine() {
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

void InteractiveApp::applyHybridDraft() {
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

void InteractiveApp::applyMPIDraft() {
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

void InteractiveApp::selectThreadOption() {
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

void InteractiveApp::applyThreadDraft() {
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

Element InteractiveApp::renderHybridInput() {
    return panel("RECURSOS MPI + OpenMP",ftxui::vbox({
        ftxui::hbox({ftxui::text("Procesos MPI  "),hybridProcessesInput_->Render()|ftxui::flex}),
        ftxui::hbox({ftxui::text("Hilos por rank  "),hybridThreadsInput_->Render()|ftxui::flex}),
        ftxui::paragraph(hybridInputError_)|ftxui::color(ftxui::Color::Red)}));
}

Element InteractiveApp::renderEngines() {
    if(isDidacticEngineMenu()) return panel("MOTOR DIDÁCTICO",didacticEngineMenu_->Render()|ftxui::flex);
    return panel("MOTOR DE EJECUCIÓN",ftxui::vbox({ftxui::paragraph(state_.cudaInfo.diagnostic),engineMenu_->Render()|ftxui::flex}));
}

Element InteractiveApp::renderThreads() {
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

// Render del modo didactico. Esta vista NO recalcula reglas de
// Conway; solo muestra la StepTrace capturada por el worker y
// la revelacion progresiva basada en el reloj de reproduccion.
bool InteractiveApp::handleHybridSelection(Event event) {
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

bool InteractiveApp::handleCudaDidacticEvent(const Event& event) {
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

std::optional<bool> InteractiveApp::handleSimulationEvent(const Event& event) {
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
    return std::nullopt;
}

}  // namespace conway::app
