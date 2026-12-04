#pragma once

#include "app/experiments/rank_timing.hpp"
#include "input/generated_input.hpp"
#include "mpi/partition.hpp"
#include "mpi/window_trace.hpp"
#include <chrono>
#include <climits>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace conway::app {

// Lobby: clients join and leave freely; the group size is fixed when the user
// starts the cluster (Publishing -> Connecting -> Ready). A failure after the
// start returns to Lobby with the message instead of ending the session.
enum class ClusterPhase { Setup, Loading, Lobby, Publishing, Connecting, Ready, Closing, Closed, Cancelled, Error };

struct ClusterSettings {
    std::string ip;
    std::string port{"8080"};
};

inline constexpr std::size_t kMinClusterClients = 1;

struct ClusterPeer {
    std::string hostname;
    std::string ip;
    std::string state;
};

struct ClusterMember {
    bool connected{};
    std::optional<int> rank;
    std::string hostname;
    std::string ip;
    int threads{};
    std::uint64_t weight{1};  // Share of the rows this node computes.
};

// The row layout every node derives from the announced weights.
inline std::vector<mpi::RowPartition> clusterRows(std::size_t height, const std::vector<ClusterMember>& members) {
    std::vector<std::uint64_t> weights;
    for (const auto& member : members) weights.push_back(member.weight);
    return mpi::partition_rows_weighted(height, weights);
}

// Boards beyond the verified limit never exist in one place: every node builds its rows.
inline bool isGiantBoard(std::size_t width, std::size_t height) {
    return width && height > mpi::windowInputCells / width;
}
inline bool giantBoardSupported(std::size_t width, std::size_t height) {
    return width && height && height <= static_cast<std::size_t>(INT_MAX) / width;
}

struct GiantDigest {
    std::uint64_t initialAlive{}, population{}, checksum{};
    bool operator==(const GiantDigest&) const = default;
};

struct ClusterMeasurement {
    InputData finalBoard;
    std::size_t generation{};
    int processes{};
    double elapsedMs{}, prepareMs{}, collectMs{};
    std::vector<RankTiming> ranks;  // One entry per rank, in rank order; empty from older binaries.
    std::optional<GiantDigest> giant;  // Set for huge boards; finalBoard then has no cells.
};

struct ClusterResult {
    std::uint64_t id{};
    std::size_t width{}, height{}, population{};
    std::optional<mpi::WindowTrace> trace;
    std::string error;
    std::optional<ClusterMeasurement> measurement;
};

// One rank's live Benchmark progress (NODES from cluster.py). Empty optionals:
// the node did not report (older client or no report yet).
struct ClusterNodeProgress {
    int rank{};
    std::string stage;  // reparto, simulacion, recoleccion, listo or empty.
    std::optional<std::uint64_t> done, total;
    std::optional<double> computeMs, haloMs, stalledS;
    bool reported() const { return !stage.empty(); }
};

struct ClusterProgress {
    std::uint64_t benchId{};
    double stallThresholdS{60};
    std::vector<ClusterNodeProgress> nodes;
};

struct ClusterState {
    ClusterPhase phase{ClusterPhase::Setup};
    std::optional<ClusterSettings> defaults;
    std::vector<ClusterMember> members;
    std::vector<ClusterPeer> lobby;
    std::string serverIp;
    bool planAvailable{};
    std::string message;
    std::string diagnosticsPath;  // Per-session Benchmark log written by cluster.py (DIAGFILE).
    ClusterProgress progress;
    std::shared_ptr<const ClusterResult> result;

    std::size_t didacticWidth{}, didacticHeight{}, benchmarkInputBytes{};

    bool active() const;
};

class ClusterSession {
public:
    struct Reset {};
    struct GiantAttempt {
        input::GenerationConfig board;
        int generations;
    };
    struct Rebalance {};  // Re-splits Benchmark rows from the last measured attempt.
    struct BenchmarkAttempt {
        int generations;
        std::shared_ptr<const InputData> initial; // Provided on the first attempt only.
    };
    using Operation = std::variant<InputData, input::GenerationConfig, Reset, mpi::WindowRequest, BenchmarkAttempt, Rebalance, GiantAttempt>;
    explicit ClusterSession(std::function<void()> notify);
    ClusterState snapshot() const;
    void loadDefaults();
    std::string start(const ClusterSettings& settings);
    std::string startGroup();
    std::optional<std::uint64_t> submit(Operation operation);
    std::shared_ptr<const ClusterResult> waitForResult(std::uint64_t id);
    void limitPendingWait();
    void close();

private:
    class Supervisor;
    void supervise(std::vector<std::string> arguments, bool defaults);
    void publish(const ClusterState& state);

    std::function<void()> notify_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    ClusterState state_;
    struct Job { std::uint64_t id; Operation operation; };
    std::optional<Job> queued_;
    std::optional<std::chrono::steady_clock::time_point> drainDeadline_;
    bool startRequested_{};
    std::uint64_t nextId_{};
    bool outstanding_{};
    std::jthread worker_;
};

std::string clusterClientCommand(const ClusterSettings& settings);

namespace detail {
// Applies one line from cluster.py to the state. Returns true when the UI must
// refresh. Exposed for unit tests of the lobby protocol.
bool applyClusterMessage(ClusterState& state, const std::vector<std::string>& data);
}

}
