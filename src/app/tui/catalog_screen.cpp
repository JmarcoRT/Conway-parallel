#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

ftxui::Component InteractiveApp::makePathInput() {
    ftxui::InputOption option;
    option.multiline = false;
    option.placeholder = "patterns/blinker.txt";
    return ftxui::Input(&state_.pathDraft, std::move(option));
}

void InteractiveApp::refreshPatterns() {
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

bool InteractiveApp::handlePatternNavigationBoundary(const Event& event) {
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

void InteractiveApp::updateCatalogPreview() {
    catalogViewport_ = {};
    detailRow_ = 0;
    playbackTimer_.request_stop();
    if(!catalog_.error.empty() || catalog_.entries.empty()) {catalogPreview_.select(PatternEntry{.error=catalog_.error.empty()?"No hay patrones disponibles.":catalog_.error});return;}
    catalogPreview_.select(catalog_.entries.at(static_cast<std::size_t>(state_.patternSelection)), clusterPatternPreflight());
}

void InteractiveApp::openCatalog(Page destination) {
    if(experiment().snapshot().active()) {state_.message="Catálogo disponible al finalizar el experimento.";return;}
    state_.returnAfterCatalog=destination;refreshPatterns();state_.page=Page::Patterns;
}

void InteractiveApp::leaveCatalog() {
    playbackTimer_.request_stop();catalogPreview_.close();
}

void InteractiveApp::selectPattern() {catalogDetail_=true;state_.patternActionsFocused=false;}

void InteractiveApp::usePattern() {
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

void InteractiveApp::selectPatternAction() {
    if(state_.patternActionSelection==0) {usePattern();return;}
    if(state_.patternActionSelection==1) {
        if(auto* session=catalogPreview_.session())session->pause();playbackTimer_.request_stop();
        state_.pathDraft.clear();pathReturnPage_=Page::Patterns;state_.page=Page::PathInput;return;
    }
    leaveCatalog();state_.page=state_.returnAfterCatalog;
}

void InteractiveApp::loadPathDraft() {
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

Element InteractiveApp::scrollDetail(std::vector<Element> rows) {
    detailRow_ = std::clamp(detailRow_, 0, std::max(0, static_cast<int>(rows.size()) - 1));
    if (!rows.empty()) rows[static_cast<std::size_t>(detailRow_)] = rows[static_cast<std::size_t>(detailRow_)] | ftxui::focus;
    return ftxui::vbox(std::move(rows)) | ftxui::yframe | ftxui::xflex | ftxui::yflex_shrink;
}

Element InteractiveApp::viewportLabel(const ui::BoardViewport& view, std::size_t height, std::size_t width,
                          std::size_t rows, std::size_t columns) {
    return ftxui::text("Viewport: filas " + std::to_string(view.row + 1) + "–" +
        std::to_string(std::min(height, view.row + rows)) + "/" + std::to_string(height) +
        " · col. " + std::to_string(view.column + 1) + "–" +
        std::to_string(std::min(width, view.column + columns)) + "/" + std::to_string(width)) | ftxui::dim;
}

Element InteractiveApp::catalogBoards(bool) {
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

Element InteractiveApp::renderPatterns(std::size_t width,std::size_t,bool) {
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

std::optional<bool> InteractiveApp::handlePatternEvent(const Event& event) {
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
    return std::nullopt;
}

}  // namespace conway::app
