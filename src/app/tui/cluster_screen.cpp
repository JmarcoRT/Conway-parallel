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
            const bool ready = state.phase == ClusterPhase::Ready;
            double totalWeight = 0;
            for (const auto& member : state.members) totalWeight += static_cast<double>(member.weight);
            std::string capacity;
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
                const auto share = std::to_string(static_cast<int>(100 * member.weight / totalWeight + 0.5));
                const auto resources = std::to_string(member.threads) + " hilos · " + share + " % filas";
                if (ready) capacity += (i ? " · R" : "R") + node + ": " + resources;
                if (wide) {
                    blocks.push_back({column(node, 7) + column(name, teamWidth) + column(role, 11) +
                        column(ip, 17) + column(rank, 9) + connection, {}});
                } else {
                    blocks.push_back({"Nodo " + node + " · " + role + " · Rank " + rank, {}, true});
                    blocks.push_back({"Equipo: " + name + " · IP: " + ip, {}});
                    blocks.push_back({"Estado: " + connection + (ready ? " · " + resources : ""), {}});
                }
            }
            if (wide && ready) blocks.push_back({"Capacidad · " + capacity, {}});
            if (ready) addCommand();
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

}
