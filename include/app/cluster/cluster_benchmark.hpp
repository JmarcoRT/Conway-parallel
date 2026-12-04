#pragma once

#include "app/cluster/cluster_benchmark_live.hpp"
#include "app/cluster/cluster_session.hpp"
#include "app/experiments/experiment_execution.hpp"

namespace conway::app {

StoredExperiment runClusterBenchmark(ClusterSession& group, const ExecutionRequest& request,
    const ExperimentExecution::PhasePublisher& phase, const std::function<bool()>& cancelled,
    ClusterBenchmarkLive* live = nullptr);

}
