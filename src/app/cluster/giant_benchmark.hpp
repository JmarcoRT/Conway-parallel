#pragma once

#include "app/cluster/cluster_benchmark.hpp"

namespace conway::app {

// Benchmark of a board beyond the verified limit: only the cluster runs it, every
// node building its own rows, and the sequential time is scaled from a smaller
// reference board measured here.
StoredExperiment runGiantClusterBenchmark(ClusterSession& group, const ExecutionRequest& request,
    const ExperimentExecution::PhasePublisher& phase, const std::function<bool()>& cancelled,
    ClusterBenchmarkLive* live);

}
