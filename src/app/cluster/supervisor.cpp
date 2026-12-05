#include "supervisor.hpp"
#include "protocol.hpp"
#include "mpi/counts.hpp"

#include <poll.h>
#include <sys/socket.h>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace conway::app {
namespace {
using namespace std::chrono_literals;
using cluster::fields;
using cluster::number;

std::filesystem::path clusterBinary() {
    if (const char* binary = std::getenv("CONWAY_CLUSTER_BIN"); binary && *binary) return binary;
    return std::filesystem::read_symlink("/proc/self/exe").parent_path() / "conway_cluster";
}

std::string phaseName(const ClusterState& state) {
    if (state.phase == ClusterPhase::Loading) return "Configuración del clúster";
    if (state.phase == ClusterPhase::Lobby) return "Lobby";
    if (state.phase == ClusterPhase::Closing) return "Cerrando sesión";
    if (state.phase == ClusterPhase::Ready) return "Grupo listo";
    return state.planAvailable ? "Conectando por MPI" : "Publicando plan";
}

}

ClusterSession::Supervisor::Supervisor(ClusterSession& session, bool defaults)
    : session_(session), defaults_(defaults), state_(session.snapshot()) {}

void ClusterSession::Supervisor::run(std::stop_token stop, std::vector<std::string> arguments) {
    try {
        serve(stop, arguments);
        if (terminal_ == ClusterPhase::Error && state_.message.empty())
            throw std::runtime_error("El proceso local terminó sin confirmar el resultado.");
    } catch (const std::exception& error) {
        terminal_ = ClusterPhase::Error;
        state_.message = phaseName(state_) + ": " + error.what();
        if (!defaults_) state_.message += " Cierre de clientes no confirmado.";
    }
    directory_.reset();
    publishFinal();
}

void ClusterSession::Supervisor::serve(std::stop_token stop, std::vector<std::string>& arguments) {
    directory_.emplace();
    if (!defaults_)
        arguments.insert(arguments.end(), {"--binary", clusterBinary().string(), "--work-dir", directory_->create()});
    cluster::Process process(arguments);
    defaultsDeadline_ = Clock::now() + 5s;
    do {
        checkDeadlines(stop, process);
        forwardStart(process);
        dispatchJob(process);
    } while (readChannel(process));
}

void ClusterSession::Supervisor::checkDeadlines(std::stop_token stop, cluster::Process& process) {
    bool drainExpired;
    {
        std::lock_guard lock(session_.mutex_);
        drainExpired = session_.drainDeadline_ && Clock::now() >= *session_.drainDeadline_;
    }
    if ((stop.stop_requested() || drainExpired) && !closing_) {
        process.requestClose();
        if (!defaults_) {
            state_.phase = ClusterPhase::Closing;
            session_.publish(state_);
        }
        closing_ = Clock::now() + 8s;
    }
    if ((closing_ && Clock::now() >= *closing_) || (defaults_ && Clock::now() >= defaultsDeadline_))
        throw std::runtime_error("Plazo de limpieza local agotado.");
}

void ClusterSession::Supervisor::forwardStart(cluster::Process& process) {
    bool startNow = false;
    {
        std::lock_guard lock(session_.mutex_);
        startNow = std::exchange(session_.startRequested_, false);
    }
    if (startNow && !closing_ && state_.phase == ClusterPhase::Lobby) process.sendCommand("START\n");
}

void ClusterSession::Supervisor::dispatchJob(cluster::Process& process) {
    std::optional<Job> job;
    if (!closing_ && state_.phase == ClusterPhase::Ready) {
        std::lock_guard lock(session_.mutex_);
        job = std::move(session_.queued_);
        session_.queued_.reset();
    }
    if (!job) return;
    std::string command;
    try { command = cluster::prepareCommand(job->operation, job->id, directory_->inputPath()); }
    catch (const std::exception& error) {
        ClusterResult result{};
        result.id = job->id;
        result.error = error.what();
        complete(std::move(result));
    }
    if (command.empty()) return;
    if (auto* attempt = std::get_if<BenchmarkAttempt>(&job->operation); attempt && attempt->initial) {
        state_.benchmarkInputBytes = std::max(state_.benchmarkInputBytes, attempt->initial->cells.size());
        attempt->initial.reset(); // entrada.bin owns the data before the worker starts.
    }
    process.sendCommand(command);
    inFlight_ = job->id;
}

bool ClusterSession::Supervisor::readChannel(cluster::Process& process) {
    pollfd reader{process.fd(), POLLIN, 0};
    const auto events = poll(&reader, 1, 50);
    if (events < 0 && errno != EINTR)
        throw std::runtime_error("No se pudo consultar el canal local del clúster.");
    if (events <= 0) return true;
    char buffer[4096];
    const auto size = recv(reader.fd, buffer, sizeof(buffer), 0);
    if (size > 0) {
        pending_.append(buffer, static_cast<std::size_t>(size));
        for (auto newline = pending_.find('\n'); newline != pending_.npos; newline = pending_.find('\n')) {
            const auto data = fields(std::string_view(pending_).substr(0, newline));
            pending_.erase(0, newline + 1);
            handleLine(data);
        }
        if (pending_.size() > 8192) throw std::runtime_error("Respuesta local demasiado larga.");
        return true;
    }
    if (size < 0 && errno != EINTR && errno != EAGAIN)
        throw std::runtime_error("Se perdió el canal local del clúster.");
    return size != 0 || !reapProcess(process);
}

bool ClusterSession::Supervisor::reapProcess(cluster::Process& process) {
    const bool confirmed = defaults_ ? state_.defaults.has_value() :
        terminal_ == ClusterPhase::Closed || terminal_ == ClusterPhase::Cancelled;
    if (const auto code = process.exitStatus(confirmed)) {
        if (defaults_ && *code == 0 && state_.defaults) terminal_ = ClusterPhase::Setup;
        if (*code != 0) terminal_ = ClusterPhase::Error;
        return true;
    }
    std::this_thread::sleep_for(20ms);
    return false;
}

void ClusterSession::Supervisor::handleLine(const std::vector<std::string>& data) {
    const auto& type = data[0];
    if (type == "DONE" && data.size() == 3) handleDone(data);
    else if (type == "BENCHRANK") handleRankTiming(data);
    else if (type == "TRACE" || type == "LOADED" || type == "REJECT" || type == "BENCHED" || type == "GIANTED" || type == "BALANCED") handleReply(data);
    else handleState(data);
}

void ClusterSession::Supervisor::handleDone(const std::vector<std::string>& data) {
    terminal_ = data[1] == "CLOSED" ? ClusterPhase::Closed :
        data[1] == "CANCELLED" ? ClusterPhase::Cancelled : ClusterPhase::Error;
    state_.message = data[2];
}

std::uint64_t ClusterSession::Supervisor::expectedId(const std::vector<std::string>& data, const char* error) const {
    const auto id = data.size() > 1 ? number<std::uint64_t>(data[1]) : std::nullopt;
    if (!inFlight_ || id != inFlight_) throw std::runtime_error(error);
    return *id;
}

void ClusterSession::Supervisor::handleRankTiming(const std::vector<std::string>& data) {
    constexpr auto error = "Tiempos por nodo de una operación desconocida.";
    if (data.size() != 9) throw std::runtime_error(error);
    expectedId(data, error);
    rankTimings_.push_back(cluster::readRankTiming(data, rankTimings_.size()));
}

void ClusterSession::Supervisor::handleReply(const std::vector<std::string>& data) {
    ClusterResult result{};
    result.id = expectedId(data, "Respuesta de una operación desconocida.");
    const auto& type = data[0];
    if (type == "TRACE") {
        result.trace = mpi::decodeWindowTrace({data.begin() + 2, data.end()});
    } else if (type == "LOADED" && data.size() == 5) {
        readLoaded(data, result);
    } else if (type == "BALANCED" && data.size() == 2) {
        // Nothing to read: the next attempt reports its rows.
    } else if (type == "BENCHED" && data.size() == 9) {
        readBenched(data, result);
    } else if (type == "GIANTED" && data.size() == 12) {
        result.measurement = cluster::readGiantMeasurement(data);
        attachRankTimings(*result.measurement);
    } else if (type == "REJECT" && data.size() == 3) {
        result.error = data[2];
        rankTimings_.clear();
    } else throw std::runtime_error("Respuesta incompleta del clúster.");
    complete(std::move(result));
}

void ClusterSession::Supervisor::readLoaded(const std::vector<std::string>& data, ClusterResult& result) {
    result.width = number<std::size_t>(data[2]).value_or(0);
    result.height = number<std::size_t>(data[3]).value_or(0);
    const auto count = mpi::checked_cell_count(result.width, result.height);
    result.population = number<std::size_t>(data[4]).value_or(count + 1);
    if (count > mpi::windowInputCells || result.population > count)
        throw std::runtime_error("Confirmación de entrada inválida.");
    state_.didacticWidth = result.width;
    state_.didacticHeight = result.height;
}

void ClusterSession::Supervisor::attachRankTimings(ClusterMeasurement& measurement) {
    if (rankTimings_.size() == static_cast<std::size_t>(measurement.processes))
        measurement.ranks = std::move(rankTimings_);
    rankTimings_.clear();
}

void ClusterSession::Supervisor::readBenched(const std::vector<std::string>& data, ClusterResult& result) {
    result.measurement = cluster::readMeasurement(data, directory_->inputPath().string() + ".result");
    attachRankTimings(*result.measurement);
    state_.benchmarkInputBytes = result.measurement->finalBoard.cells.size();
}

void ClusterSession::Supervisor::handleState(const std::vector<std::string>& data) {
    const bool wasReady = state_.phase == ClusterPhase::Ready;
    if (!detail::applyClusterMessage(state_, data)) return;
    if (state_.phase == ClusterPhase::Lobby && (wasReady || inFlight_)) {
        // The group is gone: fail the pending operation now.
        inFlight_.reset();
        std::lock_guard lock(session_.mutex_);
        session_.queued_.reset();
        session_.outstanding_ = false;
        session_.drainDeadline_.reset();
    }
    session_.publish(state_);
}

void ClusterSession::Supervisor::complete(ClusterResult result) {
    state_.result = std::make_shared<const ClusterResult>(std::move(result));
    {
        std::lock_guard lock(session_.mutex_);
        session_.outstanding_ = false;
        session_.drainDeadline_.reset();
        session_.state_ = state_;
    }
    inFlight_.reset();
    session_.changed_.notify_all();
    session_.notify_();
}

void ClusterSession::Supervisor::publishFinal() {
    state_.phase = terminal_;
    {
        std::lock_guard lock(session_.mutex_);
        session_.queued_.reset();
        session_.drainDeadline_.reset();
        session_.outstanding_ = false;
        session_.state_ = state_;
    }
    session_.changed_.notify_all();
    session_.notify_();
}

}
