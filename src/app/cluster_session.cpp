#include "app/cluster_session.hpp"
#include "mpi/counts.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

extern char** environ;

namespace conway::app {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

template<class T = int>
std::optional<T> number(std::string_view text) {
    T value;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return {};
    return value;
}

std::vector<std::string> fields(std::string_view line) {
    std::vector<std::string> result;
    for (;;) {
        const auto tab = line.find('\t');
        result.emplace_back(line.substr(0, tab));
        if (tab == line.npos) return result;
        line.remove_prefix(tab + 1);
    }
}

class Process {
public:
    explicit Process(std::vector<std::string>& args) {
        int sockets[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0)
            throw std::runtime_error("No se pudo abrir el canal local del clúster.");
        fd_ = sockets[0];
        const int child = sockets[1];
        const int flags = fcntl(fd_, F_GETFL);
        posix_spawn_file_actions_t actions;
        posix_spawnattr_t attributes;
        const bool actionsReady = posix_spawn_file_actions_init(&actions) == 0;
        const bool attributesReady = posix_spawnattr_init(&attributes) == 0;
        std::vector<char*> argv;
        for (auto& arg : args) argv.push_back(arg.data());
        argv.push_back(nullptr);
        const bool started = flags >= 0 && fcntl(fd_, F_SETFL, flags | O_NONBLOCK) == 0 &&
            actionsReady && attributesReady &&
            posix_spawn_file_actions_adddup2(&actions, child, STDIN_FILENO) == 0 &&
            posix_spawn_file_actions_adddup2(&actions, child, STDOUT_FILENO) == 0 &&
            posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0) == 0 &&
            posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP) == 0 &&
            posix_spawnattr_setpgroup(&attributes, 0) == 0 &&
            posix_spawnp(&pid_, argv.front(), &actions, &attributes, argv.data(), environ) == 0;
        if (actionsReady) posix_spawn_file_actions_destroy(&actions);
        if (attributesReady) posix_spawnattr_destroy(&attributes);
        ::close(child);
        if (!started) {
            ::close(fd_);
            throw std::runtime_error("No se pudo ejecutar python3 para iniciar el clúster.");
        }
    }

    ~Process() {
        // Keep ownership of the PID until the process group has been signalled.
        if (pid_ > 0) {
            siginfo_t info{};
            int result;
            do { result = waitid(P_PID, pid_, &info, WEXITED | WNOHANG | WNOWAIT); }
            while (result < 0 && errno == EINTR);
            if (result == 0) kill(-pid_, SIGKILL);
            while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
        }
        ::close(fd_);
    }

    int fd() const { return fd_; }

    void sendCommand(std::string_view command) const {
        const auto deadline = Clock::now() + 2s;
        while (!command.empty()) {
            const auto count = send(fd_, command.data(), command.size(), MSG_NOSIGNAL);
            if (count > 0) command.remove_prefix(count);
            else {
                if (Clock::now() >= deadline || (errno != EINTR && errno != EAGAIN))
                    throw std::runtime_error("No se pudo enviar la orden al clúster.");
                pollfd writer{fd_, POLLOUT, 0};
                poll(&writer, 1, 20);
            }
        }
    }

    void requestClose() const {
        static constexpr std::string_view command = "CLOSE\n";
        // Shutdown also delivers EOF if the command could not be written.
        send(fd_, command.data(), command.size(), MSG_NOSIGNAL);
        shutdown(fd_, SHUT_WR);
    }

    std::optional<int> exitStatus(bool confirmed) {
        siginfo_t info{};
        if (waitid(P_PID, pid_, &info, WEXITED | WNOHANG | WNOWAIT) != 0) {
            if (errno == EINTR) return {};
            throw std::runtime_error("No se pudo consultar el proceso del clúster.");
        }
        if (!info.si_pid) return {};
        if (!confirmed || info.si_code != CLD_EXITED || info.si_status != 0)
            kill(-pid_, SIGKILL);
        int status;
        pid_t result;
        do { result = waitpid(pid_, &status, 0); } while (result < 0 && errno == EINTR);
        if (result < 0) throw std::runtime_error("No se pudo recoger el proceso del clúster.");
        pid_ = -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }

private:
    int fd_{-1};
    pid_t pid_{-1};
};

class SessionDirectory {
public:
    ~SessionDirectory() {
        if (!path_.empty()) {
            std::error_code error;
            std::filesystem::remove_all(path_, error);
        }
    }

    const std::string& create() {
        auto path = (std::filesystem::temp_directory_path() / "conway-cluster-XXXXXX").string();
        if (!mkdtemp(path.data()))
            throw std::runtime_error("No se pudo crear el directorio privado del clúster.");
        path_ = std::move(path);
        return path_;
    }
    std::filesystem::path inputPath() const { return std::filesystem::path(path_) / "entrada.bin"; }

private:
    std::string path_;
};

std::string phaseName(const ClusterState& state) {
    if (state.phase == ClusterPhase::Loading) return "Configuración del clúster";
    if (state.phase == ClusterPhase::Lobby) return "Lobby";
    if (state.phase == ClusterPhase::Closing) return "Cerrando sesión";
    if (state.phase == ClusterPhase::Ready) return "Grupo listo";
    return state.planAvailable ? "Conectando por MPI" : "Publicando plan";
}

// Back to the lobby after a failed start or a lost client; the session stays open.
void returnToLobby(ClusterState& state, std::string message) {
    state.phase = ClusterPhase::Lobby;
    state.members.clear();
    state.planAvailable = false;
    state.result.reset();
    state.didacticWidth = state.didacticHeight = 0;
    state.message = std::move(message);
}

}  // namespace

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
}  // namespace detail

namespace {

std::vector<std::string> pythonCommand() {
    std::vector<std::string> args{"python3", CONWAY_CLUSTER_SCRIPT};
    if (const char* config = std::getenv("CONWAY_CLUSTER_CONFIG"); config && *config)
        args.insert(args.end(), {"--config", config});
    return args;
}

std::filesystem::path clusterBinary() {
    if (const char* binary = std::getenv("CONWAY_CLUSTER_BIN"); binary && *binary) return binary;
    return std::filesystem::read_symlink("/proc/self/exe").parent_path() / "conway_cluster";
}

void writeInput(const InputData& input, const std::filesystem::path& path) {
    const auto count = mpi::checked_cell_count(input.width, input.height);
    if (count > mpi::windowInputCells || count != input.cells.size())
        throw std::runtime_error("La entrada supera el límite MPI o tiene dimensiones inválidas.");
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << input.height << ' ' << input.width << '\n';
    out.write(reinterpret_cast<const char*>(input.cells.data()), input.cells.size());
    out.close();
    if (!out) throw std::runtime_error("No se pudo preparar la entrada del clúster.");
}

std::string prepareCommand(ClusterSession::Operation& operation, std::uint64_t id,
                           const std::filesystem::path& path) {
    std::ostringstream command;
    if (const auto* selection = std::get_if<mpi::WindowRequest>(&operation)) {
        command << "STEP " << id << ' ' << selection->generation << ' ' << selection->rank
                << ' ' << selection->row << ' ' << selection->column;
    } else if (const auto* attempt = std::get_if<ClusterSession::BenchmarkAttempt>(&operation)) {
        if (attempt->initial) writeInput(*attempt->initial, path);
        command << "BENCH " << id << ' ' << attempt->generations << ' ' << bool(attempt->initial);
    } else if (std::holds_alternative<ClusterSession::Reset>(operation)) {
        command << "RESET " << id;
    } else {
        if (const auto* board = std::get_if<InputData>(&operation)) writeInput(*board, path);
        else {
            const auto& config = std::get<input::GenerationConfig>(operation);
            if (mpi::checked_cell_count(config.width, config.height) > mpi::windowInputCells)
                throw std::runtime_error("El tablero supera el límite de entrada MPI.");
            writeInput(input::generateInput(config).input, path);
        }
        command << "LOAD " << id;
    }
    return command.str() + '\n';
}

// BENCHRANK id rank rows compute halo total prepare collect, in rank order.
RankTiming readRankTiming(const std::vector<std::string>& data, std::size_t expectedRank) {
    RankTiming timing{};
    const auto rank = number(data[2]);
    const auto rows = number<double>(data[3]);
    if (!rank || static_cast<std::size_t>(*rank) != expectedRank || *rank >= 1024 || !rows || *rows < 0)
        throw std::runtime_error("Tiempos por nodo inválidos en Benchmark MPI.");
    timing.rank = *rank;
    timing.rows = static_cast<std::size_t>(*rows);
    double* fields[] = {&timing.computeMs, &timing.haloMs, &timing.totalMs, &timing.prepareMs, &timing.collectMs};
    for (std::size_t i = 0; i < 5; ++i) {
        const auto value = number<double>(data[4 + i]);
        if (!value || !std::isfinite(*value) || *value < 0)
            throw std::runtime_error("Tiempos por nodo inválidos en Benchmark MPI.");
        *fields[i] = *value;
    }
    return timing;
}

ClusterMeasurement readMeasurement(const std::vector<std::string>& data, const std::filesystem::path& path) {
    ClusterMeasurement measurement{};
    measurement.generation = number<std::size_t>(data[2]).value_or(0);
    measurement.processes = number(data[3]).value_or(0);
    auto& board = measurement.finalBoard;
    board.width = number<std::size_t>(data[4]).value_or(0);
    board.height = number<std::size_t>(data[5]).value_or(0);
    measurement.elapsedMs = number<double>(data[6]).value_or(-1);
    measurement.prepareMs = number<double>(data[7]).value_or(-1);
    measurement.collectMs = number<double>(data[8]).value_or(-1);
    const auto count = mpi::checked_cell_count(board.width, board.height);
    if (count > mpi::windowInputCells || !measurement.generation ||
        measurement.processes < 2 || measurement.processes > 1024)
        throw std::runtime_error("Dimensiones, generación o P inválidos en Benchmark MPI.");
    for (const auto ms : {measurement.elapsedMs, measurement.prepareMs, measurement.collectMs})
        if (!std::isfinite(ms) || ms < 0) throw std::runtime_error("Tiempo inválido en Benchmark MPI.");
    std::ifstream file(path, std::ios::binary);
    board.cells.resize(count);
    if (!file.read(reinterpret_cast<char*>(board.cells.data()), count) || file.peek() != EOF)
        throw std::runtime_error("Tablero final MPI incompleto.");
    std::filesystem::remove(path);
    return measurement;
}

}  // namespace

bool ClusterState::active() const {
    return phase == ClusterPhase::Loading || phase == ClusterPhase::Lobby || phase == ClusterPhase::Publishing ||
        phase == ClusterPhase::Connecting || phase == ClusterPhase::Ready || phase == ClusterPhase::Closing;
}

ClusterSession::ClusterSession(std::function<void()> notify) : notify_(std::move(notify)) {}

ClusterState ClusterSession::snapshot() const {
    std::lock_guard lock(mutex_);
    return state_;
}

void ClusterSession::publish(const ClusterState& state) {
    {
        std::lock_guard lock(mutex_);
        state_ = state;
    }
    changed_.notify_all();
    notify_();
}

void ClusterSession::loadDefaults() {
    if (snapshot().active()) return;
    auto args = pythonCommand();
    args.push_back("ui-defaults");
    ClusterState loading{};
    loading.phase = ClusterPhase::Loading;
    publish(loading);
    worker_ = std::jthread([this, args = std::move(args)](std::stop_token stop) mutable {
        supervise(stop, std::move(args), true);
    });
}

std::string ClusterSession::start(const ClusterSettings& settings) {
    if (snapshot().active()) return {};
    in_addr address;
    if (inet_pton(AF_INET, settings.ip.c_str(), &address) != 1 || address.s_addr == INADDR_ANY)
        return "Introduce la IPv4 del servidor en ZeroTier.";
    const auto port = number(settings.port);
    if (!port || *port < 1 || *port > 65535) return "El puerto debe estar entre 1 y 65535.";

    auto args = pythonCommand();
    args.insert(args.end(), {"ui-server", "--server-ip", settings.ip, "--http-port", settings.port});
    ClusterState opening{};
    opening.phase = ClusterPhase::Lobby;
    opening.serverIp = settings.ip;
    {
        std::lock_guard lock(mutex_);
        startRequested_ = false;
    }
    publish(opening);
    worker_ = std::jthread([this, args = std::move(args)](std::stop_token stop) mutable {
        supervise(stop, std::move(args), false);
    });
    return {};
}

std::string ClusterSession::startGroup() {
    std::lock_guard lock(mutex_);
    if (state_.phase != ClusterPhase::Lobby) return "El lobby no está abierto.";
    if (state_.lobby.size() < kMinClusterClients)
        return "Se necesita al menos 1 cliente conectado (2 nodos en total).";
    startRequested_ = true;
    return {};
}

void ClusterSession::close() {
    worker_.request_stop();
}

void ClusterSession::limitPendingWait() {
    std::lock_guard lock(mutex_);
    if (outstanding_ && !drainDeadline_) drainDeadline_ = Clock::now() + 5s;
}

std::optional<std::uint64_t> ClusterSession::submit(Operation operation) {
    std::lock_guard lock(mutex_);
    if (state_.phase != ClusterPhase::Ready || outstanding_) return {};
    queued_.emplace(Job{++nextId_, std::move(operation)});
    outstanding_ = true;
    return nextId_;
}

std::shared_ptr<const ClusterResult> ClusterSession::waitForResult(std::uint64_t id) {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] {
        return state_.phase != ClusterPhase::Ready || (state_.result && state_.result->id == id);
    });
    if (state_.phase != ClusterPhase::Ready)
        throw std::runtime_error("Grupo MPI perdido durante Benchmark. " + state_.message);
    return state_.result;
}

void ClusterSession::supervise(std::stop_token stop, std::vector<std::string> args, bool defaults) {
    auto state = snapshot();
    ClusterPhase terminal = ClusterPhase::Error;
    try {
        SessionDirectory directory;
        if (!defaults)
            args.insert(args.end(), {"--binary", clusterBinary().string(), "--work-dir", directory.create()});
        Process process(args);
        std::string pending;
        std::optional<Clock::time_point> closing;
        std::optional<std::uint64_t> inFlight;
        std::vector<RankTiming> rankTimings;  // BENCHRANK lines of the attempt in flight.
        const auto complete = [&](ClusterResult result) {
            state.result = std::make_shared<const ClusterResult>(std::move(result));
            {
                std::lock_guard lock(mutex_);
                outstanding_ = false;
                drainDeadline_.reset();
                state_ = state;
            }
            inFlight.reset();
            changed_.notify_all();
            notify_();
        };
        const auto defaultsDeadline = Clock::now() + 5s;
        for (;;) {
            bool drainExpired;
            {
                std::lock_guard lock(mutex_);
                drainExpired = drainDeadline_ && Clock::now() >= *drainDeadline_;
            }
            if ((stop.stop_requested() || drainExpired) && !closing) {
                process.requestClose();
                if (!defaults) {
                    state.phase = ClusterPhase::Closing;
                    publish(state);
                }
                closing = Clock::now() + 8s;
            }
            if ((closing && Clock::now() >= *closing) || (defaults && Clock::now() >= defaultsDeadline))
                throw std::runtime_error("Plazo de limpieza local agotado.");

            bool startNow = false;
            {
                std::lock_guard lock(mutex_);
                startNow = std::exchange(startRequested_, false);
            }
            if (startNow && !closing && state.phase == ClusterPhase::Lobby) process.sendCommand("START\n");

            std::optional<Job> job;
            if (!closing && state.phase == ClusterPhase::Ready) {
                std::lock_guard lock(mutex_);
                job = std::move(queued_);
                queued_.reset();
            }
            if (job) {
                std::string command;
                try { command = prepareCommand(job->operation, job->id, directory.inputPath()); }
                catch (const std::exception& error) {
                    ClusterResult result{};
                    result.id = job->id;
                    result.error = error.what();
                    complete(std::move(result));
                }
                if (!command.empty()) {
                    if (auto* attempt = std::get_if<BenchmarkAttempt>(&job->operation); attempt && attempt->initial) {
                        state.benchmarkInputBytes = std::max(state.benchmarkInputBytes, attempt->initial->cells.size());
                        attempt->initial.reset(); // entrada.bin owns the data before the worker starts.
                    }
                    process.sendCommand(command);
                    inFlight = job->id;
                }
            }
            pollfd reader{process.fd(), POLLIN, 0};
            const auto events = poll(&reader, 1, 50);
            if (events < 0 && errno != EINTR)
                throw std::runtime_error("No se pudo consultar el canal local del clúster.");
            if (events > 0) {
                char buffer[4096];
                const auto size = recv(reader.fd, buffer, sizeof(buffer), 0);
                if (size > 0) {
                    pending.append(buffer, static_cast<std::size_t>(size));
                    for (auto newline = pending.find('\n'); newline != pending.npos; newline = pending.find('\n')) {
                        const auto data = fields(std::string_view(pending).substr(0, newline));
                        pending.erase(0, newline + 1);
                        if (data[0] == "DONE" && data.size() == 3) {
                            terminal = data[1] == "CLOSED" ? ClusterPhase::Closed :
                                data[1] == "CANCELLED" ? ClusterPhase::Cancelled : ClusterPhase::Error;
                            state.message = data[2];
                        } else if (data[0] == "BENCHRANK") {
                            const auto id = data.size() == 9 ? number<std::uint64_t>(data[1]) : std::nullopt;
                            if (!inFlight || id != inFlight)
                                throw std::runtime_error("Tiempos por nodo de una operación desconocida.");
                            rankTimings.push_back(readRankTiming(data, rankTimings.size()));
                        } else if (data[0] == "TRACE" || data[0] == "LOADED" || data[0] == "REJECT" || data[0] == "BENCHED") {
                            const auto id = data.size() > 1 ? number<std::uint64_t>(data[1]) : std::nullopt;
                            if (!inFlight || id != inFlight)
                                throw std::runtime_error("Respuesta de una operación desconocida.");
                            ClusterResult result{};
                            result.id = *id;
                            if (data[0] == "TRACE") {
                                result.trace = mpi::decodeWindowTrace({data.begin() + 2, data.end()});
                            } else if (data[0] == "LOADED" && data.size() == 5) {
                                result.width = number<std::size_t>(data[2]).value_or(0);
                                result.height = number<std::size_t>(data[3]).value_or(0);
                                const auto count = mpi::checked_cell_count(result.width, result.height);
                                result.population = number<std::size_t>(data[4]).value_or(count + 1);
                                if (count > mpi::windowInputCells || result.population > count)
                                    throw std::runtime_error("Confirmación de entrada inválida.");
                                state.didacticWidth = result.width;
                                state.didacticHeight = result.height;
                            } else if (data[0] == "BENCHED" && data.size() == 9) {
                                result.measurement = readMeasurement(data, directory.inputPath().string() + ".result");
                                if (rankTimings.size() == static_cast<std::size_t>(result.measurement->processes))
                                    result.measurement->ranks = std::move(rankTimings);
                                rankTimings.clear();
                                state.benchmarkInputBytes = result.measurement->finalBoard.cells.size();
                            } else if (data[0] == "REJECT" && data.size() == 3) {
                                result.error = data[2];
                                rankTimings.clear();
                            } else throw std::runtime_error("Respuesta incompleta del clúster.");
                            complete(std::move(result));
                        } else {
                            const bool wasReady = state.phase == ClusterPhase::Ready;
                            if (!detail::applyClusterMessage(state, data)) continue;
                            if (state.phase == ClusterPhase::Lobby && (wasReady || inFlight)) {
                                // The group is gone: fail the pending operation now.
                                inFlight.reset();
                                std::lock_guard lock(mutex_);
                                queued_.reset();
                                outstanding_ = false;
                                drainDeadline_.reset();
                            }
                            publish(state);
                        }
                    }
                    if (pending.size() > 8192) throw std::runtime_error("Respuesta local demasiado larga.");
                    continue;
                }
                if (size < 0 && errno != EINTR && errno != EAGAIN)
                    throw std::runtime_error("Se perdió el canal local del clúster.");
                if (size == 0) {
                    const bool confirmed = defaults ? state.defaults.has_value() :
                        terminal == ClusterPhase::Closed || terminal == ClusterPhase::Cancelled;
                    if (const auto code = process.exitStatus(confirmed)) {
                        if (defaults && *code == 0 && state.defaults) terminal = ClusterPhase::Setup;
                        if (*code != 0) terminal = ClusterPhase::Error;
                        break;
                    }
                    std::this_thread::sleep_for(20ms);
                }
            }
        }
        if (terminal == ClusterPhase::Error && state.message.empty())
            throw std::runtime_error("El proceso local terminó sin confirmar el resultado.");
    } catch (const std::exception& error) {
        terminal = ClusterPhase::Error;
        state.message = phaseName(state) + ": " + error.what();
        if (!defaults) state.message += " Cierre de clientes no confirmado.";
    }
    state.phase = terminal;
    {
        std::lock_guard lock(mutex_);
        queued_.reset();
        drainDeadline_.reset();
        outstanding_ = false;
        state_ = state;
    }
    changed_.notify_all();
    notify_();
}

std::string clusterClientCommand(const ClusterSettings& settings) {
    in_addr address;
    const auto port = number(settings.port);
    if (inet_pton(AF_INET, settings.ip.c_str(), &address) != 1 || address.s_addr == INADDR_ANY ||
        !port || *port < 1 || *port > 65535) return {};
    return "python3 scripts/cluster/cluster.py client --server-ip " + settings.ip +
        " --http-port " + settings.port;
}

}  // namespace conway::app
