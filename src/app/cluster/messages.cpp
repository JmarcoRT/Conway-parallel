#include "protocol.hpp"

#include <cmath>
#include <stdexcept>
#include <utility>

namespace conway::app {
namespace {
using cluster::number;

// Back to the lobby after a failed start or a lost client; the session stays open.
void returnToLobby(ClusterState& state, std::string message) {
    state.phase = ClusterPhase::Lobby;
    state.members.clear();
    state.planAvailable = false;
    state.result.reset();
    state.didacticWidth = state.didacticHeight = 0;
    state.message = std::move(message);
}

}

namespace detail {
bool applyClusterMessage(ClusterState& state, const std::vector<std::string>& data) {
    const auto& type = data[0];
    if (type == "DEFAULTS" && (data.size() == 3 || data.size() == 4)) {
        state.defaults = ClusterSettings{data[1], data[2]};
        return false;
    }
    if (type == "LOBBY" && data.size() >= 2) {
        const auto count = number<std::size_t>(data[1]);
        if (!count || *count > 4096 || data.size() != 2 + 3 * *count)
            throw std::runtime_error("Lista del lobby inválida.");
        state.lobby.clear();
        for (std::size_t i = 0; i < *count; ++i)
            state.lobby.push_back({data[2 + 3 * i], data[3 + 3 * i], data[4 + 3 * i]});
        if (state.phase == ClusterPhase::Publishing && state.members.empty()) state.phase = ClusterPhase::Lobby;
        return true;
    }
    if (type == "NODES" && data.size() >= 4) {
        const auto id = number<std::uint64_t>(data[1]);
        const auto threshold = number<double>(data[2]);
        const auto count = number<std::size_t>(data[3]);
        if (!id || !threshold || !count || *count > 1024 || data.size() != 4 + 7 * *count)
            throw std::runtime_error("Progreso por nodo inválido.");
        ClusterProgress progress{*id, *threshold, {}};
        const auto optional = [](const std::string& text) -> std::optional<double> {
            if (text.empty()) return std::nullopt;
            const auto value = number<double>(text);
            return value && std::isfinite(*value) && *value >= 0 ? value : std::nullopt;
        };
        for (std::size_t i = 0; i < *count; ++i) {
            const auto* f = &data[4 + 7 * i];
            ClusterNodeProgress node{};
            node.rank = number(f[0]).value_or(static_cast<int>(i));
            node.stage = f[1];
            if (const auto v = optional(f[2])) node.done = static_cast<std::uint64_t>(*v);
            if (const auto v = optional(f[3])) node.total = static_cast<std::uint64_t>(*v);
            node.computeMs = optional(f[4]);
            node.haloMs = optional(f[5]);
            node.stalledS = optional(f[6]);
            progress.nodes.push_back(std::move(node));
        }
        state.progress = std::move(progress);
        return true;
    }
    if (type == "DIAGFILE" && data.size() == 2) {
        state.diagnosticsPath = data[1];
        return true;
    }
    if (type == "LOBBY_ERROR" && data.size() == 2) {
        if (state.phase == ClusterPhase::Closing) return false;
        if (state.phase == ClusterPhase::Lobby) state.message = data[1];
        else returnToLobby(state, data[1]);
        return true;
    }
    if (type == "STARTING" && data.size() >= 2) {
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
    if (type == "PLAN") {
        state.planAvailable = true;
        if (state.phase != ClusterPhase::Closing) state.phase = ClusterPhase::Connecting;
        return true;
    }
    if ((type == "JOIN" && data.size() == 2) || (type == "MEMBER" && data.size() == 5)) {
        const auto id = number(data[1]);
        if (!id || *id < 0 || static_cast<std::size_t>(*id) >= state.members.size())
            throw std::runtime_error("Nodo fuera del plan.");
        auto& member = state.members[*id];
        member.connected = true;
        if (type == "MEMBER") {
            const auto rank = number(data[2]);
            if (rank != id) throw std::runtime_error("Rank fuera del plan.");
            member.rank = rank;
            member.hostname = data[3];
            member.ip = data[4];
        }
        return type == "JOIN";
    }
    if (type == "READY") {
        if (state.members.empty()) throw std::runtime_error("Grupo listo sin miembros.");
        for (const auto& member : state.members)
            if (!member.rank) throw std::runtime_error("Falta confirmar un rank.");
        if (!state.planAvailable) throw std::runtime_error("El plan aún no está disponible.");
        if (state.phase != ClusterPhase::Closing) state.phase = ClusterPhase::Ready;
        return true;
    }
    return false;
}
}

}
