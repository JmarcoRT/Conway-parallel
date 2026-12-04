#pragma once

#include "app/cluster/cluster_session.hpp"
#include "core/bit_board.hpp"

#include <chrono>
#include <functional>
#include <stdexcept>

namespace conway::app::detail {

struct PackedRun {
    double elapsedMs{};
    std::size_t population{};
};

// One thread with the cluster's 64-cell kernel; packing stays outside the time.
inline PackedRun runPackedSequential(const InputData& board, int generations) {
    auto state = core::make_bit_state(board.width, board.height);
    for (std::size_t r = 0; r < board.height; ++r)
        core::pack_row({board.cells.data() + r * board.width, board.width}, state.row(r + 1));
    const auto start = std::chrono::steady_clock::now();
    core::step_bits(state, static_cast<std::uint64_t>(generations), false);
    const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
    return {elapsed.count(), core::count_alive(state, false)};
}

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
