#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

void InteractiveApp::makeClusterForm() {
    ftxui::InputOption input;
    input.multiline = false;
    clusterFields_ = {ftxui::Input(&clusterDraft_.ip, input), ftxui::Input(&clusterDraft_.port, input)};
    ftxui::ButtonOption button = ftxui::ButtonOption::Simple();
    button.transform = [](const ftxui::EntryState& entry) {
        auto label = ftxui::text("[ " + entry.label + " ]") | ftxui::bold;
        if (!entry.focused) return label;
        return colorsEnabled() ? label | ftxui::bgcolor(identityCyan()) |
            ftxui::color(ftxui::Color::RGB(25, 32, 38)) : label | ftxui::inverted;
    };
    clusterButton_ = ftxui::Button("Abrir lobby", [this] {
        clusterScroll_ = 0;
        clusterInputError_ = clusterSession_->start(clusterDraft_);
    }, button);
    clusterForm_ = ftxui::Container::Vertical({clusterFields_[0], clusterFields_[1], clusterButton_});
    Add(clusterForm_);
    // Disabled look while the lobby has no client; the session also refuses it.
    ftxui::ButtonOption startButton = button;
    startButton.transform = [this](const ftxui::EntryState& entry) {
        auto label = ftxui::text("[ " + entry.label + " ]") | ftxui::bold;
        if (!clusterCanStart()) return label | ftxui::dim;
        if (!entry.focused) return label;
        return colorsEnabled() ? label | ftxui::bgcolor(identityCyan()) |
            ftxui::color(ftxui::Color::RGB(25, 32, 38)) : label | ftxui::inverted;
    };
    clusterStartButton_ = ftxui::Button("Iniciar cluster", [this] { startClusterGroup(); }, startButton);
    Add(clusterStartButton_);

    clusterDidacticButton_ = ftxui::Button("Visualización didáctica", [this] {
        clusterSetupError_.clear();
        state_.page = Page::ClusterSetup;
        clusterCatalogButton_->TakeFocus();
    }, button);
    clusterBenchmarkButton_ = ftxui::Button("Benchmark", [this] {
        if (clusterSession_->snapshot().phase != ClusterPhase::Ready) return;
        if (experiment_->snapshot().active()) {
            clusterInputError_ = "Espera a que termine el Benchmark local.";
            return;
        }
        clusterInputError_.clear();
        if (!clusterBenchmark_) {
            clusterBenchmark_ = std::make_unique<ExperimentExecution>([this] { screen_.PostEvent(Event::Custom); },
                [this](const ExecutionRequest& request, const ExperimentExecution::PhasePublisher& phase) {
                    return runClusterBenchmark(*clusterSession_, request, phase, [this] {
                        return cancelClusterBenchmark_.load();
                    }, &clusterLive_);
                }, true);
        }
        clusterBenchmarkMode_ = true;
        state_.page = Page::ComparisonConfig;
        clusterBenchmarkForm_->TakeFocus();
    }, button);
    clusterReadyActions_ = ftxui::Container::Horizontal({clusterDidacticButton_, clusterBenchmarkButton_});
    Add(clusterReadyActions_);
    clusterCatalogButton_ = ftxui::Button("Catálogo de patrones / ruta manual", [this] {
        openCatalog(Page::ClusterSetup);
    }, button);
    ftxui::Components setup{clusterCatalogButton_};
    for (std::size_t i = 0; i < clusterGeneratorFields_.size(); ++i) {
        clusterGeneratorFields_[i] = ftxui::Input(&clusterGenerator_.values[i], input);
        setup.push_back(clusterGeneratorFields_[i]);
    }
    clusterGenerateButton_ = ftxui::Button("Generar e iniciar", [this] {
        std::array<std::string, kExperimentFieldCount> errors;
        const auto generated = parseGeneratedBoard(clusterGenerator_.values, errors);
        for (const auto& error : errors) {
            if (!error.empty()) {
                clusterSetupError_ = error;
                return;
            }
        }
        try {
            if (mpi::checked_cell_count(generated.width, generated.height) > mpi::windowInputCells)
                throw std::runtime_error("El tablero supera el límite de entrada MPI.");
            startClusterDidactic(generated, "Tablero generado");
        } catch (const std::exception& error) {
            clusterSetupError_ = error.what();
        }
    }, button);
    setup.push_back(clusterGenerateButton_);
    clusterSetupForm_ = ftxui::Container::Vertical(std::move(setup));
    Add(clusterSetupForm_);
}

void InteractiveApp::openCluster() {
    if (!clusterSession_) {
        clusterSession_ = std::make_unique<ClusterSession>([this] { screen_.PostEvent(Event::Custom); });
        clusterSession_->loadDefaults();
    }
    clusterScroll_ = 0;
    state_.message.clear();
    state_.page = Page::Cluster;
    clusterFields_.front()->TakeFocus();
}

bool InteractiveApp::clusterCanStart() const {
    if (!clusterSession_) return false;
    const auto state = clusterSession_->snapshot();
    return state.phase == ClusterPhase::Lobby && state.lobby.size() >= kMinClusterClients;
}

void InteractiveApp::startClusterGroup() {
    clusterScroll_ = 0;
    clusterInputError_ = clusterSession_->startGroup();
}

bool InteractiveApp::handleClusterEvent(const Event& event) {
    const auto state = clusterSession_->snapshot();
    if (event == Event::Escape) {
        goBack();
        return true;
    }
    if (state.phase == ClusterPhase::Lobby) {
        if (event == Event::Return || (event.is_character() &&
            (event.character() == "i" || event.character() == "I"))) {
            startClusterGroup();
            return true;
        }
    }
    if (state.phase == ClusterPhase::Ready) {
        if (event == Event::Tab || event == Event::TabReverse) {
            (clusterBenchmarkButton_->Focused() ? clusterDidacticButton_ : clusterBenchmarkButton_)->TakeFocus();
            return true;
        }
        if (event == Event::Return || event == Event::ArrowLeft || event == Event::ArrowRight)
            return clusterReadyActions_->OnEvent(event);
    }
    if (event == Event::PageUp || event == Event::PageDown || (state.active() &&
        (event == Event::ArrowUp || event == Event::ArrowDown))) {
        const int page = std::max(1, clusterPageRows_ - 1);
        const int delta = event == Event::PageUp ? -page : event == Event::PageDown ? page :
            event == Event::ArrowUp ? -1 : 1;
        clusterScroll_ = std::max(0, clusterScroll_ + delta);
        return true;
    }
    if (state.active()) return true;
    const auto before = clusterDraft_;
    const bool handled = clusterForm_->OnEvent(event);
    if (before.ip != clusterDraft_.ip || before.port != clusterDraft_.port) clusterInputError_.clear();
    return handled;
}

std::string InteractiveApp::clusterPhaseLabel(ClusterPhase phase) {
    switch (phase) {
        case ClusterPhase::Setup: return {};
        case ClusterPhase::Loading: return "Cargando configuración";
        case ClusterPhase::Lobby: return "Lobby abierto";
        case ClusterPhase::Publishing: return "Publicando plan";
        case ClusterPhase::Connecting: return "Conectando por MPI";
        case ClusterPhase::Ready: return "Grupo listo";
        case ClusterPhase::Closing: return "Cerrando sesión";
        case ClusterPhase::Closed: return "Sesión cerrada";
        case ClusterPhase::Cancelled: return "Sesión cancelada";
        case ClusterPhase::Error: return "Error de sesión";
    }
    return {};
}

Element InteractiveApp::renderCluster() {
    const auto state = clusterSession_->snapshot();
    ftxui::Elements content;
    auto status = clusterPhaseLabel(state.phase);
    if (state.phase == ClusterPhase::Ready) status += " · P=" + std::to_string(state.members.size());
    if (state.phase == ClusterPhase::Lobby)
        status += " · " + std::to_string(state.lobby.size() + 1) + (state.lobby.empty() ? " nodo (" : " nodos (") +
            std::to_string(state.lobby.size()) + (state.lobby.size() == 1 ? " cliente" : " clientes") + " + servidor)";
    if (!status.empty()) content.push_back(heading(std::move(status)));
    if (state.phase == ClusterPhase::Lobby) {
        content.push_back(ftxui::paragraph(clusterDraft_.ip + ":" + clusterDraft_.port +
            " · sin plazo de espera · el tamaño del grupo se fija al iniciar"));
        content.push_back(clusterStartButton_->Render());
        if (!clusterCanStart())
            content.push_back(ftxui::paragraph("Se necesita al menos 1 cliente conectado (2 nodos en total).") |
                ftxui::dim);
    } else if (state.active() && state.phase != ClusterPhase::Loading) {
        auto endpoint = clusterDraft_.ip + ":" + clusterDraft_.port;
        content.push_back(ftxui::paragraph(endpoint + " · " + std::to_string(state.members.size()) + " nodos"));
        if (state.planAvailable &&
            (state.phase != ClusterPhase::Ready || controls::terminalSize().columns >= 50))
            content.push_back(ftxui::text("Plan disponible"));
    }
    if (state.phase == ClusterPhase::Ready) {
        if (controls::terminalSize().columns < 50)
            content.push_back(ftxui::vbox({clusterDidacticButton_->Render(), clusterBenchmarkButton_->Render()}));
        else content.push_back(ftxui::hbox({clusterDidacticButton_->Render(), ftxui::text("   "),
            clusterBenchmarkButton_->Render()}));
        if (!clusterInputError_.empty()) content.push_back(ftxui::paragraph(clusterInputError_));
    }
    if (!state.active()) {
        constexpr std::array labels{"IP del servidor", "Puerto"};
        for (std::size_t i = 0; i < labels.size(); ++i) {
            content.push_back(ftxui::hbox({ftxui::text(std::string(labels[i]) + ": ") |
                ftxui::size(ftxui::WIDTH, ftxui::EQUAL, 24), clusterFields_[i]->Render() | ftxui::flex}));
        }
        content.push_back(clusterButton_->Render());
    }
    content.push_back(ui::allocatedElement([this, state](int width, int height) {
        didactic_view::Blocks blocks;
        const auto message = clusterInputError_.empty() ? state.message : clusterInputError_;
        if (!message.empty()) blocks.push_back({message, {}, true});
        const auto command = clusterClientCommand(clusterDraft_);
        const auto addCommand = [&] {
            if (command.empty()) return;
            blocks.push_back({"Comando para cada cliente · desde la raíz del repositorio", {}, true});
            blocks.push_back({command, {}});
        };
        const auto column = [](const std::string& value, int size) {
            const auto text = fitContextLabel(value, size);
            return text + std::string(size - ftxui::string_width(text), ' ');
        };
        if (state.phase == ClusterPhase::Lobby) {
            // Same table layout as the group members below.
            const int nameWidth = std::max(24, width - 48);
            const bool wideLobby = width >= 80;
            if (wideLobby) blocks.push_back({column("Nodo", 7) + column("Equipo", nameWidth) +
                column("Rol", 11) + column("IP ZeroTier", 17) + "Estado", {}, true});
            const auto addPeer = [&](const std::string& node, const std::string& name, const std::string& role,
                                     const std::string& ip, const std::string& peerState) {
                if (wideLobby) {
                    blocks.push_back({column(node, 7) + column(name, nameWidth) + column(role, 11) +
                        column(ip, 17) + peerState, {}});
                } else {
                    blocks.push_back({"Nodo " + node + " · " + role + " · " + name, {}, true});
                    blocks.push_back({"IP: " + ip + " · " + peerState, {}});
                }
            };
            addPeer("0", "Este equipo", "Servidor", clusterDraft_.ip, "Lobby abierto");
            for (const auto& peer : state.lobby)
                addPeer("—", peer.hostname, "Cliente", peer.ip, peer.state);
            if (state.lobby.empty())
                blocks.push_back({"Aún no hay clientes. Ejecuta el comando en cada equipo; "
                                  "se reintentan solos hasta que el servidor esté arriba.", {}});
            addCommand();
        }
        const int teamWidth = std::max(24, width - 65);
        const bool wide = width >= 97 && std::none_of(state.members.begin(), state.members.end(),
            [&](const ClusterMember& member) { return ftxui::string_width(member.hostname) >= teamWidth; });
        const bool showMembers = !state.members.empty() && state.active() && state.phase != ClusterPhase::Lobby;
        if (state.phase != ClusterPhase::Lobby && (!showMembers || state.phase != ClusterPhase::Ready)) addCommand();
        if (showMembers) {
            if (wide) blocks.push_back({column("Nodo", 7) + column("Equipo", teamWidth) +
                column("Rol", 11) + column("IP anunciada", 17) + column("Rank", 9) + "Estado", {}, true});
            for (std::size_t i = 0; i < state.members.size(); ++i) {
                const auto& member = state.members[i];
                const auto node = std::to_string(i);
                const std::string role = i == 0 ? "Servidor" : "Cliente";
                const std::string rank = member.rank ? std::to_string(*member.rank) : "—";
                const std::string ip = member.ip.empty() ? "No disponible" : member.ip;
                const std::string name = member.hostname.empty() ? "No disponible" : member.hostname;
                const std::string connection = member.rank ? "Confirmado" :
                    member.connected ? "MPI conectado" :
                    i > 0 ? "Conectando" : state.planAvailable ? "En espera" : "Preparando";
                if (wide) {
                    blocks.push_back({column(node, 7) + column(name, teamWidth) + column(role, 11) +
                        column(ip, 17) + column(rank, 9) + connection, {}});
                } else {
                    blocks.push_back({"Nodo " + node + " · " + role + " · Rank " + rank, {}, true});
                    blocks.push_back({"Equipo: " + name + " · IP: " + ip, {}});
                    blocks.push_back({"Estado: " + connection, {}});
                }
            }
            if (state.phase == ClusterPhase::Ready) addCommand();
        }
        auto rows = mpiDidacticRows(blocks, std::max(1, width));
        auto visible = std::max(1, height);
        const bool scroll = static_cast<int>(rows.size()) > visible && visible > 1;
        if (scroll) --visible;
        clusterPageRows_ = visible;
        const auto total = static_cast<int>(rows.size());
        clusterScroll_ = std::clamp(clusterScroll_, 0, std::max(0, total - visible));
        const auto end = std::min(total, clusterScroll_ + visible);
        ftxui::Elements shown;
        for (int i = clusterScroll_; i < end; ++i) shown.push_back(std::move(rows[i]));
        if (scroll) shown.push_back(ftxui::text("Líneas " + std::to_string(clusterScroll_ + 1) + "–" +
            std::to_string(end) + "/" + std::to_string(total) + " · PgUp/PgDn") | ftxui::dim);
        return ftxui::vbox(std::move(shown));
    }) | ftxui::flex);
    return panel("Sesión del clúster", ftxui::vbox(std::move(content)));
}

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
        const auto part = mpi::partition_rows(playback.height, size, window.rank);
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
    const auto part = mpi::partition_rows(p.height, size, p.window.rank);
    const auto& window = p.window;
    const auto position = "Ventana filas " +
        didactic_view::rowRange(window.row, std::min(window.row + mpi::windowRows, p.height)) +
        " · col. " + didactic_view::rowRange(window.column, std::min(window.column + mpi::windowColumns, p.width));
    const bool sameWindow = p.trace && p.trace->selection.row == window.row &&
        p.trace->selection.column == window.column;

    didactic_view::Blocks global, local;
    didactic_view::heading(global, "GLOBAL");
    didactic_view::text(global, position);
    if (p.trace) didactic_view::clusterGlobal(global, *p.trace, stage, size, sameWindow);
    else didactic_view::text(global, "Tablero " + std::to_string(p.width) + " × " + std::to_string(p.height) +
                             " · Células vivas: " + std::to_string(p.population));

    const auto& member = p.members[window.rank];
    didactic_view::heading(local, p.view == 2 ? "AYUDA MPI" : "LOCAL");
    didactic_view::text(local, "Equipo: " + (member.hostname.empty() ? std::string("No disponible") : member.hostname) +
                        " · Rank " + std::to_string(window.rank));
    didactic_view::clusterPartition(local, part);
    didactic_view::text(local, position);
    if (p.trace) didactic_view::clusterLocal(local, *p.trace, stage, part, sameWindow, p.view == 2);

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

ClusterBenchmarkMemoryContext InteractiveApp::clusterBenchmarkMemory() const {
    const auto group = clusterSession_->snapshot();
    if (group.phase != ClusterPhase::Ready) return {};
    auto context = detail::clusterMemoryContext(group);
    context.uiBytes = retainedUiPayload();
    if (clusterBenchmark_) context.previousStudyBytes = clusterBenchmark_->retainedResultBytes();
    return context;
}

InputPreflight InteractiveApp::clusterPatternPreflight() const {
    if (!clusterBenchmarkMode_ || state_.returnAfterCatalog != Page::ComparisonConfig) return {};
    return [this](std::size_t width, std::size_t height) {
        detail::validateClusterPatternLoad(width, height, clusterBenchmarkMemory());
    };
}

void InteractiveApp::returnToCluster() {
    clusterBenchmarkMode_ = false;
    cancelClusterBenchmark_ = false;
    clusterCancelAsking_ = false;
    clusterTicker_.request_stop();
    completionPendingId_ = 0;
    state_.page = Page::Cluster;
    clusterBenchmarkButton_->TakeFocus();
}

// Refreshes the cluster run screen twice a second (elapsed time, estimates,
// node progress) until the run ends; data arriving also refreshes it.
void InteractiveApp::startClusterTicker() {
    clusterTicker_.request_stop();
    clusterTicker_ = std::jthread([this](std::stop_token token) {
        std::mutex mutex;
        std::condition_variable_any wake;
        std::unique_lock lock(mutex);
        while (!wake.wait_for(lock, token, 500ms, [] { return false; }) && !token.stop_requested()) {
            if (clusterLive_.snapshot().ended != LiveClock::time_point{}) break;
            screen_.PostEvent(Event::Custom);
        }
    });
}

Element InteractiveApp::renderClusterRunScreen(const ExecutionSnapshot& snapshot) {
    const auto group = clusterSession_->snapshot();
    ClusterRunInput input;
    input.live = clusterLive_.snapshot();
    input.progress = group.progress;
    input.members.assign(group.members.size(), {});
    for (const auto& member : group.members)
        if (member.rank && *member.rank >= 0 && static_cast<std::size_t>(*member.rank) < input.members.size())
            input.members[static_cast<std::size_t>(*member.rank)] = member;
    input.now = LiveClock::now();
    input.cancel = cancelClusterBenchmark_ ? ClusterRunInput::Cancel::Waiting :
        clusterCancelAsking_ ? ClusterRunInput::Cancel::Asking : ClusterRunInput::Cancel::None;
    if (group.phase == ClusterPhase::Error || group.phase == ClusterPhase::Lobby)
        input.groupError = group.message.empty() ? "un cliente se desconectó." : group.message;
    else if (group.phase == ClusterPhase::Closing) input.groupError = "cerrando la sesión MPI.";
    input.preparing = snapshot.phase == ExecutionPhase::Preparing;
    input.progressEnabled = liveProgressEnabled();
    input.attemptsDone = snapshot.completedWork;
    input.attemptsTotal = snapshot.totalWork;
    const auto terminal = controls::terminalSize();
    const auto layout = ui::theme::layoutFor(terminal.columns, terminal.rows);
    const auto theme = ui::theme::current();
    resultRows_ = 1; resultRow_ = 0;
    auto body = ftxui::Make<ui::AllocatedElement>([input, layout, theme](int width, int height) {
        return renderClusterRun(input, layout, width, height, theme);
    });
    return panel("BENCHMARK DEL CLÚSTER", std::move(body));
}

std::optional<bool> InteractiveApp::handleClusterBenchmarkEvent(const Event& event) {
    if (clusterBenchmarkMode_ && state_.page == Page::ExperimentExecution && clusterCancelAsking_) {
        if (!experiment().snapshot().active()) clusterCancelAsking_ = false;
        else if (event.is_character()) {
            const auto key = event.character();
            if (key == "s" || key == "S") { clusterCancelAsking_ = false; cancelClusterBenchmark_ = true; }
            else if (key == "n" || key == "N") clusterCancelAsking_ = false;
            return true;
        }
    }
    if (clusterBenchmarkMode_ && state_.page == Page::ExperimentExecution && event.is_character() &&
        (event.character() == "e" || event.character() == "E")) {
        exportClusterBenchmark();
        return true;
    }
    if (clusterBenchmarkMode_ && state_.page == Page::ComparisonConfig &&
        clusterSession_->snapshot().phase != ClusterPhase::Ready && event != Event::Escape) return true;
    return std::nullopt;
}

}  // namespace conway::app
