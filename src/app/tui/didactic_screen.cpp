#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

void InteractiveApp::armDidacticTimer() {didacticTickAt_=std::chrono::steady_clock::now();schedulePlaybackTick();}

void InteractiveApp::startDidactic() {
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

void InteractiveApp::resetMPIView() {
    mpiDidacticHelpReturn_=0; mpiDidacticView_=0; mpiDidacticRank_=0; mpiDidacticRow_=0; mpiDidacticCol_=0;
    mpiErrorDetails_=false;mpiSelectedRow_=0;mpiFollowRow_=false;
}

void InteractiveApp::createDidactic() {createDidactic(state_.engine,state_.mpiProcesses);}

void InteractiveApp::createDidactic(Engine engine,int processes,int threadsPerRank) {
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

didactic_view::Blocks InteractiveApp::mpiLocalBlocks(const mpi::MpiStepTrace& trace,DidacticStage stage,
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

std::vector<Element> InteractiveApp::mpiDidacticRows(const didactic_view::Blocks& blocks,int width,int columnOffset,int* selectedLine) {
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

Element InteractiveApp::renderMPIError(const DidacticFrame& frame) {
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

Element InteractiveApp::renderMPIDidactic(std::shared_ptr<const DidacticFrame> snapshot) {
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

std::string InteractiveApp::didacticThreadSummary(const DidacticFrame& frame) const {
    const auto working=std::count_if(frame.workers.begin(),frame.workers.end(),
        [](const auto& worker) { return worker.cells_processed>0; });
    return "Hilos: "+std::to_string(frame.requested_threads)+" solicitados · "+
        std::to_string(frame.effective_threads)+" creados · "+std::to_string(working)+" con trabajo";
}

Element InteractiveApp::renderCompactDidactic(std::shared_ptr<const DidacticFrame> snapshot) {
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

Element InteractiveApp::allWorkers(const DidacticFrame& frame) {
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

Element InteractiveApp::didacticBoards(std::shared_ptr<const DidacticFrame> snapshot, bool paired) {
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

Element InteractiveApp::renderDidactic(std::size_t width, std::size_t height, bool compact) {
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
Element InteractiveApp::partitionIndicator(const DidacticFrame& frame) {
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
Element InteractiveApp::renderDidacticWorkers(const DidacticFrame& frame, bool colors) {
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

std::optional<bool> InteractiveApp::handleMPIDidacticEvent(const Event& event) {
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
    return std::nullopt;
}

std::optional<bool> InteractiveApp::handleDidacticEvent(const Event& event) {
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
    return std::nullopt;
}

}  // namespace conway::app
