#pragma once

#include "app/cluster_benchmark_live.hpp"
#include "app/cluster_session.hpp"
#include "ui/theme.hpp"

#include <ftxui/dom/elements.hpp>
#include <string>
#include <vector>

namespace conway::app {

// Everything the cluster Benchmark execution screen shows; a plain snapshot so
// the view is a pure function that tests can render at any terminal size.
struct ClusterRunInput {
    enum class Cancel { None, Asking, Waiting };
    ClusterBenchmarkLiveView live;
    ClusterProgress progress;            // Latest NODES (rank 0 and clients).
    std::vector<ClusterMember> members;  // Hostname and IP by rank.
    LiveClock::time_point now{};
    Cancel cancel{Cancel::None};
    std::string groupError;  // The group was lost (client down): shown in red.
    bool preparing{};        // Input being generated or loaded before the rounds.
    bool progressEnabled{true};  // false with CONWAY_PROGRESS=0.
    std::uint64_t attemptsDone{}, attemptsTotal{};  // Measured attempts (warm-ups included).
};

// `layout` comes from the whole terminal (ui::theme::layoutFor); width and
// height are the box the screen gets inside the app frame.
ftxui::Element renderClusterRun(const ClusterRunInput& input, ui::theme::Layout layout, int width, int height,
                                const ui::theme::Theme& theme);

// Plain-text lines of the screen, for tests and logs (same content, no styles).
std::vector<std::string> clusterRunLines(const ClusterRunInput& input, ui::theme::Layout layout, int width,
                                         int height, const ui::theme::Theme& theme);

// Name of the node holding the group back (highest compute per generation, 15 %
// above the median of the rest), or empty when balanced or without data.
std::string slowestNode(const ClusterProgress& progress, const std::vector<ClusterMember>& members);

} // namespace conway::app
