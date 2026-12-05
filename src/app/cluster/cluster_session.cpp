#include "app/cluster/cluster_session.hpp"
#include "protocol.hpp"
#include "supervisor.hpp"

#include <arpa/inet.h>

#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace conway::app {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using cluster::number;

std::vector<std::string> pythonCommand() {
    std::vector<std::string> args{"python3", CONWAY_CLUSTER_SCRIPT};
    if (const char* config = std::getenv("CONWAY_CLUSTER_CONFIG"); config && *config)
        args.insert(args.end(), {"--config", config});
    return args;
}

}

bool ClusterState::active() const {
    return phase == ClusterPhase::Loading || phase == ClusterPhase::Lobby || phase == ClusterPhase::Publishing ||
        phase == ClusterPhase::Connecting || phase == ClusterPhase::Ready || phase == ClusterPhase::Closing;
}

ClusterSession::ClusterSession(std::function<void()> notify) : notify_(std::move(notify)) {}

ClusterState ClusterSession::snapshot() const {
    std::lock_guard lock(mutex_);
    return state_;
}

void ClusterSession::publish(const ClusterState& state) {
    {
        std::lock_guard lock(mutex_);
        state_ = state;
    }
    changed_.notify_all();
    notify_();
}

void ClusterSession::loadDefaults() {
    if (snapshot().active()) return;
    auto args = pythonCommand();
    args.push_back("ui-defaults");
    ClusterState loading{};
    loading.phase = ClusterPhase::Loading;
    publish(loading);
    supervise(std::move(args), true);
}

std::string ClusterSession::start(const ClusterSettings& settings) {
    if (snapshot().active()) return {};
    in_addr address;
    if (inet_pton(AF_INET, settings.ip.c_str(), &address) != 1 || address.s_addr == INADDR_ANY)
        return "Introduce la IPv4 del servidor en ZeroTier.";
    const auto port = number(settings.port);
    if (!port || *port < 1 || *port > 65535) return "El puerto debe estar entre 1 y 65535.";

    auto args = pythonCommand();
    args.insert(args.end(), {"ui-server", "--server-ip", settings.ip, "--http-port", settings.port});
    ClusterState opening{};
    opening.phase = ClusterPhase::Lobby;
    opening.serverIp = settings.ip;
    {
        std::lock_guard lock(mutex_);
        startRequested_ = false;
    }
    publish(opening);
    supervise(std::move(args), false);
    return {};
}

std::string ClusterSession::startGroup() {
    std::lock_guard lock(mutex_);
    if (state_.phase != ClusterPhase::Lobby) return "El lobby no está abierto.";
    if (state_.lobby.size() < kMinClusterClients)
        return "Se necesita al menos 1 cliente conectado (2 nodos en total).";
    startRequested_ = true;
    return {};
}

void ClusterSession::close() {
    worker_.request_stop();
}

void ClusterSession::limitPendingWait() {
    std::lock_guard lock(mutex_);
    if (outstanding_ && !drainDeadline_) drainDeadline_ = Clock::now() + 5s;
}

std::optional<std::uint64_t> ClusterSession::submit(Operation operation) {
    std::lock_guard lock(mutex_);
    if (state_.phase != ClusterPhase::Ready || outstanding_) return {};
    queued_.emplace(Job{++nextId_, std::move(operation)});
    outstanding_ = true;
    return nextId_;
}

std::shared_ptr<const ClusterResult> ClusterSession::waitForResult(std::uint64_t id) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] {
        return state_.phase != ClusterPhase::Ready || (state_.result && state_.result->id == id);
    });
    if (state_.phase != ClusterPhase::Ready)
        throw std::runtime_error("Grupo MPI perdido durante Benchmark. " + state_.message);
    return state_.result;
}

void ClusterSession::supervise(std::vector<std::string> arguments, bool defaults) {
    worker_ = std::jthread([this, arguments = std::move(arguments), defaults](std::stop_token stop) mutable {
        Supervisor(*this, defaults).run(stop, std::move(arguments));
    });
}

std::string clusterClientCommand(const ClusterSettings& settings) {
    in_addr address;
    const auto port = number(settings.port);
    if (inet_pton(AF_INET, settings.ip.c_str(), &address) != 1 || address.s_addr == INADDR_ANY ||
        !port || *port < 1 || *port > 65535) return {};
    return "python3 scripts/cluster/cluster.py client --server-ip " + settings.ip +
        " --http-port " + settings.port;
}

}
