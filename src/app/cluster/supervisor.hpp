#pragma once

#include "app/cluster/cluster_session.hpp"
#include "process.hpp"

#include <chrono>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace conway::app {

// Runs one cluster.py process from the session's worker thread: forwards queued
// operations, applies its messages to the state and always publishes a final phase.
class ClusterSession::Supervisor {
public:
    Supervisor(ClusterSession& session, bool defaults);
    void run(std::stop_token stop, std::vector<std::string> arguments);

private:
    using Clock = std::chrono::steady_clock;

    void serve(std::stop_token stop, std::vector<std::string>& arguments);
    void checkDeadlines(std::stop_token stop, cluster::Process& process);
    void forwardStart(cluster::Process& process);
    void dispatchJob(cluster::Process& process);
    // False once the process has closed the channel and exited.
    bool readChannel(cluster::Process& process);
    bool reapProcess(cluster::Process& process);
    void handleLine(const std::vector<std::string>& data);
    void handleDone(const std::vector<std::string>& data);
    void handleRankTiming(const std::vector<std::string>& data);
    void handleReply(const std::vector<std::string>& data);
    void handleState(const std::vector<std::string>& data);
    void readLoaded(const std::vector<std::string>& data, ClusterResult& result);
    void readBenched(const std::vector<std::string>& data, ClusterResult& result);
    std::uint64_t expectedId(const std::vector<std::string>& data, const char* error) const;
    void complete(ClusterResult result);
    void publishFinal();

    ClusterSession& session_;
    const bool defaults_;
    ClusterState state_;
    ClusterPhase terminal_{ClusterPhase::Error};
    std::optional<cluster::SessionDirectory> directory_;  // Removed before the final phase.
    std::string pending_;
    std::optional<Clock::time_point> closing_;
    Clock::time_point defaultsDeadline_{};
    std::optional<std::uint64_t> inFlight_;
    std::vector<RankTiming> rankTimings_;  // BENCHRANK lines of the attempt in flight.
};

}
