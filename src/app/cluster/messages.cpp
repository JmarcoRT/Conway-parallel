#include "protocol.hpp"

#include <cmath>
#include <stdexcept>
#include <utility>

namespace conway::app {
namespace {
using cluster::number;
using Fields = std::vector<std::string>;

void returnToLobby(ClusterState& state, std::string message) {
    state.phase = ClusterPhase::Lobby;
    state.members.clear();
    state.planAvailable = false;
    state.result.reset();
    state.didacticWidth = state.didacticHeight = 0;
    state.message = std::move(message);
}

bool applyDefaults(ClusterState& state, const Fields& data) {
    state.defaults = ClusterSettings{data[1], data[2]};
    return false;
}

bool applyLobby(ClusterState& state, const Fields& data) {
    const auto count = number<std::size_t>(data[1]);
    if (!count || *count > 4096 || data.size() != 2 + 3 * *count)
        throw std::runtime_error("Lista del lobby inválida.");
    state.lobby.clear();
    for (std::size_t i = 0; i < *count; ++i)
        state.lobby.push_back({data[2 + 3 * i], data[3 + 3 * i], data[4 + 3 * i]});
    if (state.phase == ClusterPhase::Publishing && state.members.empty()) state.phase = ClusterPhase::Lobby;
    return true;
}

std::optional<double> measure(const std::string& text) {
    if (text.empty()) return std::nullopt;
    const auto value = number<double>(text);
    return value && std::isfinite(*value) && *value >= 0 ? value : std::nullopt;
}

ClusterNodeProgress readNodeProgress(const std::string* fields, std::size_t index) {
    ClusterNodeProgress node{};
    node.rank = number(fields[0]).value_or(static_cast<int>(index));
    node.stage = fields[1];
    if (const auto v = measure(fields[2])) node.done = static_cast<std::uint64_t>(*v);
    if (const auto v = measure(fields[3])) node.total = static_cast<std::uint64_t>(*v);
    node.computeMs = measure(fields[4]);
    node.haloMs = measure(fields[5]);
    node.stalledS = measure(fields[6]);
    return node;
}

bool applyNodes(ClusterState& state, const Fields& data) {
    const auto id = number<std::uint64_t>(data[1]);
    const auto threshold = number<double>(data[2]);
    const auto count = number<std::size_t>(data[3]);
    if (!id || !threshold || !count || *count > 1024 || data.size() != 4 + 7 * *count)
        throw std::runtime_error("Progreso por nodo inválido.");
    ClusterProgress progress{*id, *threshold, {}};
    for (std::size_t i = 0; i < *count; ++i)
        progress.nodes.push_back(readNodeProgress(&data[4 + 7 * i], i));
    state.progress = std::move(progress);
    return true;
}

bool applyLobbyError(ClusterState& state, const Fields& data) {
    if (state.phase == ClusterPhase::Closing) return false;
    if (state.phase == ClusterPhase::Lobby) state.message = data[1];
    else returnToLobby(state, data[1]);
    return true;
}

bool applyStarting(ClusterState& state, const Fields& data) {
    const auto nodes = number(data[1]);
    if (!nodes || *nodes < 2 || *nodes > 1024 ||
        (data.size() != 2 && data.size() != 2 + 2 * static_cast<std::size_t>(*nodes - 1)))
        throw std::runtime_error("Inicio del clúster inválido.");
    state.members.assign(*nodes, {});
    state.members.front().ip = state.serverIp;
    if (data.size() > 2)
        for (int i = 1; i < *nodes; ++i) {
            state.members[i].hostname = data[2 * i];
            state.members[i].ip = data[2 * i + 1];
        }
    state.planAvailable = false;
    state.message.clear();
    if (state.phase != ClusterPhase::Closing) state.phase = ClusterPhase::Publishing;
    return true;
}

bool applyPlan(ClusterState& state) {
    state.planAvailable = true;
    if (state.phase != ClusterPhase::Closing) state.phase = ClusterPhase::Connecting;
    return true;
}

ClusterMember& plannedMember(ClusterState& state, const Fields& data) {
    const auto id = number(data[1]);
    if (!id || *id < 0 || static_cast<std::size_t>(*id) >= state.members.size())
        throw std::runtime_error("Nodo fuera del plan.");
    auto& member = state.members[*id];
    member.connected = true;
    return member;
}

bool applyMember(ClusterState& state, const Fields& data) {
    auto& member = plannedMember(state, data);
    const auto rank = number(data[2]);
    if (rank != number(data[1])) throw std::runtime_error("Rank fuera del plan.");
    member.rank = rank;
    member.hostname = data[3];
    member.ip = data[4];
    const auto threads = number(data[5]);
    const auto weight = number<std::uint64_t>(data[6]);
    if (!threads || *threads < 1 || !weight || *weight < 1 || *weight > mpi::maxRowWeight)
        throw std::runtime_error("Capacidad de nodo inválida.");
    member.threads = *threads;
    member.weight = *weight;
    return false;
}

bool applyReady(ClusterState& state) {
    if (state.members.empty()) throw std::runtime_error("Grupo listo sin miembros.");
    for (const auto& member : state.members)
        if (!member.rank) throw std::runtime_error("Falta confirmar un rank.");
    if (!state.planAvailable) throw std::runtime_error("El plan aún no está disponible.");
    if (state.phase != ClusterPhase::Closing) state.phase = ClusterPhase::Ready;
    return true;
}

}

namespace detail {
bool applyClusterMessage(ClusterState& state, const std::vector<std::string>& data) {
    const auto& type = data[0];
    const auto size = data.size();
    if (type == "DEFAULTS" && (size == 3 || size == 4)) return applyDefaults(state, data);
    if (type == "LOBBY" && size >= 2) return applyLobby(state, data);
    if (type == "NODES" && size >= 4) return applyNodes(state, data);
    if (type == "DIAGFILE" && size == 2) {
        state.diagnosticsPath = data[1];
        return true;
    }
    if (type == "LOBBY_ERROR" && size == 2) return applyLobbyError(state, data);
    if (type == "STARTING" && size >= 2) return applyStarting(state, data);
    if (type == "PLAN") return applyPlan(state);
    if (type == "JOIN" && size == 2) {
        plannedMember(state, data);
        return true;
    }
    if (type == "MEMBER" && size == 7) return applyMember(state, data);
    if (type == "READY") return applyReady(state);
    return false;
}
}

}
