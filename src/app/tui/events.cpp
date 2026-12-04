#include "interactive_app.hpp"

namespace conway::app {

using namespace std::chrono_literals;

// Background refresh: the events posted by sessions, workers and timers.

bool InteractiveApp::handleRefresh() {
    syncClusterState();
    const bool didacticBecameReady = pollSessions();
    if (exitIfDrained()) return true;
    const unsigned pending = pendingEvents_.exchange(0, std::memory_order_acq_rel);
    if ((pending & kBenchmarkEvent) != 0) receiveBenchmarkResult();
    if ((pending & kPlaybackEvent) != 0) runPlaybackTick(didacticBecameReady);
    return true;
}

void InteractiveApp::syncClusterState() {
    if (state_.page == Page::ClusterDidactic) pollClusterDidactic();
    if (clusterSession_ && state_.page == Page::Cluster) {
        const auto cluster = clusterSession_->snapshot();
        if (cluster.phase != clusterDisplayPhase_) {
            clusterScroll_ = 0;
            clusterInputError_.clear();  // A stale hint must not hide the new phase message.
            clusterDisplayPhase_ = cluster.phase;
            if (cluster.phase == ClusterPhase::Ready) clusterDidacticButton_->TakeFocus();
            if (cluster.phase == ClusterPhase::Lobby) clusterStartButton_->TakeFocus();
        }
        if (!clusterDefaultsApplied_ && !cluster.active()) {
            if (cluster.defaults) clusterDraft_ = *cluster.defaults;
            clusterDefaultsApplied_ = true;
        }
    }
    const auto execution=experiment().snapshot();
    if (clusterBenchmarkMode_ && state_.page == Page::ExperimentExecution && cancelClusterBenchmark_ &&
        !execution.active()) {
        const auto group = clusterSession_->snapshot().phase;
        if (group == ClusterPhase::Ready || group == ClusterPhase::Closed || group == ClusterPhase::Lobby)
            returnToCluster();
    }
    if(execution.phase==ExecutionPhase::Error || (execution.phase==ExecutionPhase::Finished &&
       state_.page!=Page::ExperimentExecution && state_.page!=Page::BenchmarkResults)) completionPendingId_=0;
}

bool InteractiveApp::pollSessions() {
    catalogPreview_.poll();
    if(normalSession_) {
        normalSession_->poll();
        if(!normalSession_->error().empty() && state_.page==Page::Simulation)state_.message=normalSession_->error();
    }
    bool didacticBecameReady=false;
    if(state_.didactic) {
        const bool preparing=state_.didactic->isPreparing();state_.didactic->poll();
        didacticBecameReady=preparing && state_.didactic->isReady();
        if(!state_.didactic->errorMessage().empty()) state_.message=state_.didactic->usesMPI()
            ? "Error: captura MPI detenida." : state_.didactic->errorMessage();
        if(didacticBecameReady && state_.page==Page::Didactic && state_.didactic->isPlaying()) armDidacticTimer();
    }
    return didacticBecameReady;
}

bool InteractiveApp::exitIfDrained() {
    if ((exitRequested_ || exitWhenExperimentFinishes_) && !experiment().snapshot().active() &&
        catalogPreview_.drained() && (!clusterSession_ || !clusterSession_->snapshot().active()) &&
        (!normalSession_ || normalSession_->closed()) && (!state_.didactic || state_.didactic->closed())) {
        screen_.Exit();
        return true;
    }
    return false;
}

void InteractiveApp::runPlaybackTick(bool didacticBecameReady) {
    if (state_.page == Page::ClusterDidactic && clusterPlayback_.playing && !clusterPlayback_.ticket) {
        advanceClusterStage();
        armClusterPlayback();
    } else if(state_.page==Page::Simulation && normalSession_ && normalSession_->isRunning()) {
        normalSession_->advanceIfRunning();
        if(!normalSession_->error().empty())state_.message=normalSession_->error();
        if(normalSession_->isRunning())schedulePlaybackTick();
    } else if(state_.page==Page::CudaDidactic && normalSession_ && normalSession_->isRunning()) {
        const auto now=std::chrono::steady_clock::now();
        cudaDidactic_.tick(*normalSession_,now-cudaPlaybackTickAt_);
        cudaPlaybackTickAt_=now;
        if(!normalSession_->error().empty()) state_.message=normalSession_->error();
        if(normalSession_->isRunning()) scheduleCudaPlayback();
    } else if(state_.page==Page::Patterns && catalogPreview_.session() && catalogPreview_.session()->isRunning()) {
        catalogPreview_.session()->advanceIfRunning();schedulePlaybackTick();
    } else if (state_.page == Page::Didactic && state_.didactic &&
               state_.didactic->isPlaying() && state_.didactic->isReady() && !didacticBecameReady) {
        const auto now=std::chrono::steady_clock::now();
        state_.didactic->tick(now-didacticTickAt_);didacticTickAt_=now;
        if (state_.didactic->isPlaying() && state_.didactic->isReady()) schedulePlaybackTick();
}
}

}  // namespace conway::app
