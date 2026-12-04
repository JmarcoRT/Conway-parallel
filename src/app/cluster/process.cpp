#include "process.hpp"

#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <stdexcept>
#include <utility>

extern char** environ;

namespace conway::app::cluster {

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
}

Process::Process(std::vector<std::string>& args) {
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

Process::~Process() {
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

void Process::sendCommand(std::string_view command) const {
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

void Process::requestClose() const {
    static constexpr std::string_view command = "CLOSE\n";
    // Shutdown also delivers EOF if the command could not be written.
    send(fd_, command.data(), command.size(), MSG_NOSIGNAL);
    shutdown(fd_, SHUT_WR);
}

std::optional<int> Process::exitStatus(bool confirmed) {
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

SessionDirectory::~SessionDirectory() {
    if (!path_.empty()) {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
}

const std::string& SessionDirectory::create() {
    auto path = (std::filesystem::temp_directory_path() / "conway-cluster-XXXXXX").string();
    if (!mkdtemp(path.data()))
        throw std::runtime_error("No se pudo crear el directorio privado del clúster.");
    path_ = std::move(path);
    return path_;
}

}
