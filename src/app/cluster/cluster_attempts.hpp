#pragma once

#include "app/cluster/cluster_session.hpp"

#include <functional>
#include <stdexcept>

namespace conway::app::detail {

inline void checkGroup(ClusterSession& group) {
    const auto state = group.snapshot();
    if (state.phase != ClusterPhase::Ready)
        throw std::runtime_error("Grupo MPI perdido durante Benchmark. " + state.message);
}

// Submits one operation and waits for its reply; throws if the group rejects it.
inline std::shared_ptr<const ClusterResult> runOperation(ClusterSession& group, ClusterSession::Operation operation,
        const std::function<void(std::uint64_t)>& submitted = {}) {
    const auto id = group.submit(std::move(operation));
    if (!id) throw std::runtime_error("El grupo MPI dejó de estar disponible para Benchmark.");
    if (submitted) submitted(*id);
    auto result = group.waitForResult(*id);
    if (!result->error.empty()) throw std::runtime_error(result->error);
    return result;
}

}
