#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

Element InteractiveApp::renderClusterSetup() {
    ftxui::Elements rows{clusterCatalogButton_->Render()};
    if (controls::terminalSize().rows >= 23) rows.push_back(ftxui::separator());
    if (controls::terminalSize().rows >= 20) rows.push_back(heading("Tablero generado"));
    constexpr std::array labels{"Ancho", "Alto", "Densidad (%)", "Semilla"};
    for (std::size_t i = 0; i < labels.size(); ++i)
        rows.push_back(ftxui::hbox({ftxui::text(std::string(labels[i]) + ": ") |
            ftxui::size(ftxui::WIDTH, ftxui::EQUAL, 16), clusterGeneratorFields_[i]->Render() | ftxui::flex}));
    rows.push_back(clusterGenerateButton_->Render());
    if (!clusterSetupError_.empty())
        rows.push_back(ftxui::paragraph(clusterSetupError_) | ftxui::color(ftxui::Color::Red));
    return panel("Entrada · Visualización didáctica", ftxui::vbox(std::move(rows)));
}

void InteractiveApp::startClusterDidactic(ClusterSession::Operation operation, std::string name) {
    playbackTimer_.request_stop();
    pendingEvents_.fetch_and(~kPlaybackEvent, std::memory_order_acq_rel);
    const auto group = clusterSession_->snapshot();
    const auto ticket = clusterSession_->submit(std::move(operation));
    if (!ticket) {
        clusterSetupError_ = "El grupo no está disponible para cargar la entrada.";
        return;
    }
    clusterPlayback_ = {};
    clusterPlayback_.label = std::move(name);
    clusterPlayback_.ticket = ticket;
    clusterPlayback_.members = group.members;
    clusterPlayback_.loading = true;
    state_.message.clear();
    state_.page = Page::ClusterDidactic;
}

void InteractiveApp::armClusterPlayback() {
    const auto& playback = clusterPlayback_;
    if (playback.playing && !playback.ticket && !playback.leaving)
        schedulePlaybackTick(std::chrono::milliseconds(static_cast<int>(2000. / playback.speed)));
}

void InteractiveApp::requestClusterStep() {
    auto& playback = clusterPlayback_;
    if (!playback.width || playback.ticket || playback.leaving) return;
    playback.requested = playback.window;
    playback.requested.generation = playback.generation;
    playback.ticket = clusterSession_->submit(playback.requested);
    if (!playback.ticket) {
        playback.playing = false;
        playback.error = "El grupo no está disponible para capturar.";
    } else playback.error.clear();
}

void InteractiveApp::advanceClusterStage() {
    auto& playback = clusterPlayback_;
    if (playback.ticket || playback.leaving) return;
    if (playback.trace && playback.stage + 1 < didactic_view::clusterStages.size()) ++playback.stage;
    else requestClusterStep();
    playback.scroll = 0;
}

void InteractiveApp::resetClusterBoard() {
    auto& playback = clusterPlayback_;
    playback.trace.reset();
    playback.stage = 0;
    playback.scroll = 0;
    playback.loading = true;
    playback.ticket = clusterSession_->submit(ClusterSession::Reset{});
    if (!playback.ticket) {
        playback.loading = false;
        playback.error = "El grupo no está disponible para reiniciar.";
    }
}

void InteractiveApp::pollClusterDidactic() {
    auto& playback = clusterPlayback_;
    const auto group = clusterSession_->snapshot();
    if (group.phase == ClusterPhase::Closing) return;
    if (group.phase != ClusterPhase::Ready) {
        playback.ticket.reset();
        playback.playing = false;
        playback.loading = false;
        playback.error = group.message.empty() ? "Se perdió el grupo MPI." : group.message;
    }
    if (playback.ticket && group.result && group.result->id == *playback.ticket) {
        playback.ticket.reset();
        const bool wasLoading = std::exchange(playback.loading, false);
        if (!playback.leaving) {
            if (std::exchange(playback.restart, false)) {
                resetClusterBoard();
            } else if (!group.result->error.empty()) {
                playback.playing = false;
                playback.error = group.result->error;
            } else if (wasLoading && group.result->width) {
                const bool newBoard = !playback.width;
                playback.width = group.result->width;
                playback.height = group.result->height;
                playback.population = group.result->population;
                playback.generation = 0;
                if (newBoard) {
                    const auto first = mpi::partition_rows(playback.height, playback.members.size(), 0);
                    playback.window.row = first.endRow() > mpi::windowRows / 2
                        ? std::min(first.endRow() - mpi::windowRows / 2,
                                   playback.height - std::min(playback.height, mpi::windowRows)) : 0;
                }
                requestClusterStep();
            } else if (const auto& trace = group.result->trace;
                       trace && trace->width == playback.width && trace->height == playback.height &&
                       trace->selection == playback.requested) {
                playback.trace = *trace;
                playback.generation = trace->selection.generation + 1;
                playback.population = trace->aliveAfter;
                playback.stage = 0;
                playback.scroll = 0;
                armClusterPlayback();
            } else {
                playback.playing = false;
                playback.error = "La respuesta MPI no corresponde a la ventana solicitada.";
            }
        }
    }
    if (playback.leaving && !playback.ticket) {
        clusterPlayback_ = {};
        clusterScroll_ = 0;
        state_.page = Page::Cluster;
    }
}

void InteractiveApp::leaveClusterDidactic() {
    auto& playback = clusterPlayback_;
    if (playback.leaving) {
        clusterSession_->close();
        return;
    }
    playbackTimer_.request_stop();
    pendingEvents_.fetch_and(~kPlaybackEvent, std::memory_order_acq_rel);
    playback.leaving = true;
    playback.playing = false;
    if (playback.ticket) clusterSession_->limitPendingWait();
    pollClusterDidactic();
}

bool InteractiveApp::handleClusterDidactic(const Event& event) {
    auto& playback = clusterPlayback_;
    if (event == Event::Escape) {
        leaveClusterDidactic();
        return true;
    }
    if (playback.leaving) return true;
    if (event == Event::PageUp || event == Event::PageDown || event == Event::Home || event == Event::End) {
        const int page = std::max(1, playback.pageRows - 1);
        const int maxOffset = playback.maxScroll;
        playback.scroll = event == Event::Home ? 0 : event == Event::End ? maxOffset :
            std::clamp(playback.scroll + (event == Event::PageDown ? page : -page), 0, maxOffset);
        return true;
    }
    if (playback.width && (event == Event::ArrowUp || event == Event::ArrowDown ||
                           event == Event::ArrowLeft || event == Event::ArrowRight)) {
        auto& window = playback.window;
        const auto move = [](std::size_t& offset, std::size_t end, bool forward) {
            offset = forward ? std::min(offset + 1, end) : offset ? offset - 1 : 0;
        };
        if (event == Event::ArrowUp || event == Event::ArrowDown)
            move(window.row, playback.height - std::min(playback.height, mpi::windowRows), event == Event::ArrowDown);
        else move(window.column, playback.width - std::min(playback.width, mpi::windowColumns), event == Event::ArrowRight);
        playback.scroll = 0;
        return true;
    }
    if (!event.is_character()) return true;
    const auto key = event.character();
    if (key == " " || key == "p" || key == "P") {
        playback.playing = !playback.playing;
        if (playback.playing) armClusterPlayback();
        else {
            playbackTimer_.request_stop();
            pendingEvents_.fetch_and(~kPlaybackEvent, std::memory_order_acq_rel);
        }
    } else if ((key == "n" || key == "N") && !playback.playing) {
        advanceClusterStage();
    } else if ((key == "r" || key == "R") && playback.width) {
        playbackTimer_.request_stop();
        pendingEvents_.fetch_and(~kPlaybackEvent, std::memory_order_acq_rel);
        playback.playing = false;
        playback.error.clear();
        playback.trace.reset();
        if (playback.ticket) playback.restart = true;
        else resetClusterBoard();
    } else if (key == "v" || key == "V") {
        if (playback.view == 1) playback.previousView = playback.view;
        playback.view = (playback.view + 1) % 3;
        playback.scroll = 0;
    } else if (key == "d" || key == "D") {
        if (playback.view == 2) playback.view = playback.previousView;
        else { playback.previousView = playback.view; playback.view = 2; }
        playback.scroll = 0;
    } else if ((key == "[" || key == "]") && playback.width) {
        const auto size = static_cast<int>(playback.members.size());
        auto& window = playback.window;
        window.rank = (window.rank + size + (key == "]" ? 1 : -1)) % size;
        const auto part = clusterRows(playback.height, playback.members)[window.rank];
        if (!part.empty() && (window.row >= part.endRow() || window.row + mpi::windowRows <= part.firstRow))
            window.row = std::min(part.firstRow, playback.height - std::min(playback.height, mpi::windowRows));
        playback.scroll = 0;
    } else if (key == "+" || key == "=" || key == "-") {
        playback.speed = std::clamp(playback.speed * (key == "-" ? 0.5 : 2.0), 0.25, 8.0);
        armClusterPlayback();
    }
    return true;
}

Element InteractiveApp::renderClusterDidactic() {
    auto& playback = clusterPlayback_;
    const auto stage = didactic_view::clusterStages[playback.stage];
    const auto visible = playback.trace ? playback.trace->selection.generation +
        (stage == DidacticStage::GenerationResult) : playback.generation;
    const bool preparingBoard = playback.restart || playback.loading;
    const bool closing = playback.leaving && clusterSession_->snapshot().phase == ClusterPhase::Closing;
    const auto label = closing ? "Cerrando sesión · esperando confirmación" :
        playback.leaving ? "Volviendo a la sesión · esperando confirmación" :
        preparingBoard ? "Preparando G0" :
        playback.ticket ? "Capturando" : playback.playing ? "Reproduciendo" : "En pausa";
    const auto generation = std::string("Visible: ") + (preparingBoard ? "—" : "G" + std::to_string(visible)) +
        " · Capturada: " + (playback.trace ? "G" + std::to_string(playback.generation) : "—");
    static constexpr std::array views{"global", "local", "ayuda"};
    ftxui::Elements status{heading(label), ftxui::text(generation),
        ftxui::paragraph("Paso " + std::to_string(playback.stage + 1) + " de 6 · " + didactic_view::stage(stage)),
        ftxui::paragraph("Vista " + std::string(views[playback.view]) + " · " + playback.label)};
    if (!playback.error.empty())
        status.push_back(ftxui::paragraph(playback.error) | ftxui::color(ftxui::Color::Red));
    status.push_back(ui::allocatedElement([this, stage](int w, int h) {
        return renderClusterCapture(stage, w, h);
    }) | ftxui::flex);
    return panel("DIDÁCTICA MPI · CLÚSTER", ftxui::vbox(std::move(status)));
}

Element InteractiveApp::renderClusterCapture(DidacticStage stage, int width, int height) {
    auto& p = clusterPlayback_;
    if (!p.width) return ftxui::text("Esperando la entrada del grupo MPI.");
    const int size = static_cast<int>(p.members.size());
    const auto slices = clusterRows(p.height, p.members);
    const auto& part = slices[p.window.rank];
    const auto& window = p.window;
    const auto position = "Ventana filas " +
        didactic_view::rowRange(window.row, std::min(window.row + mpi::windowRows, p.height)) +
        " · col. " + didactic_view::rowRange(window.column, std::min(window.column + mpi::windowColumns, p.width));
    const bool sameWindow = p.trace && p.trace->selection.row == window.row &&
        p.trace->selection.column == window.column;

    didactic_view::Blocks global, local;
    didactic_view::heading(global, "GLOBAL");
    didactic_view::text(global, position);
    if (p.trace) didactic_view::clusterGlobal(global, *p.trace, stage, slices, sameWindow);
    else didactic_view::text(global, "Tablero " + std::to_string(p.width) + " × " + std::to_string(p.height) +
                             " · Células vivas: " + std::to_string(p.population));

    const auto& member = p.members[window.rank];
    didactic_view::heading(local, p.view == 2 ? "AYUDA MPI" : "LOCAL");
    didactic_view::text(local, "Equipo: " + (member.hostname.empty() ? std::string("No disponible") : member.hostname) +
                        " · Rank " + std::to_string(window.rank));
    didactic_view::clusterPartition(local, part);
    didactic_view::text(local, position);
    if (p.trace) didactic_view::clusterLocal(local, *p.trace, stage, slices, window.rank, sameWindow, p.view == 2);

    const bool paired = width >= 110 && height >= 14 && p.view != 2;
    std::vector<std::vector<Element>> columns;
    if (p.view == 0 || paired) columns.push_back(mpiDidacticRows(global, paired ? width / 2 - 1 : width, 0));
    if (p.view != 0 || paired) columns.push_back(mpiDidacticRows(local, paired ? width / 2 - 1 : width, 0));
    const int visible = std::max(1, height - 1);
    int total = 0;
    for (const auto& column : columns) total = std::max(total, static_cast<int>(column.size()));
    p.pageRows = visible;
    p.maxScroll = std::max(0, total - visible);
    p.scroll = std::clamp(p.scroll, 0, p.maxScroll);
    ftxui::Elements panels;
    for (auto& column : columns) {
        const auto first = std::min(p.scroll, static_cast<int>(column.size()));
        const auto end = std::min(first + visible, static_cast<int>(column.size()));
        if (!panels.empty()) panels.push_back(ftxui::separator());
        auto panel = ftxui::vbox(ftxui::Elements(column.begin() + first, column.begin() + end)) | ftxui::flex;
        if (paired) panel = panel | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, width / 2 - 1);
        panels.push_back(std::move(panel));
    }
    return ftxui::vbox({ftxui::hbox(std::move(panels)) | ftxui::flex,
        ftxui::text("Líneas " + std::to_string(p.scroll + 1) + "–" +
            std::to_string(std::min(total, p.scroll + visible)) + "/" + std::to_string(total) +
            " · PgUp/PgDn") | ftxui::dim});
}

}
