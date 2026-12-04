#pragma once

#include <sys/types.h>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace conway::app::cluster {

// The local cluster.py child, spoken to over a socket pair; owns its process group.
class Process {
public:
    explicit Process(std::vector<std::string>& args);
    ~Process();
    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    int fd() const { return fd_; }
    void sendCommand(std::string_view command) const;
    void requestClose() const;
    // Empty while the child is still running; reaps it otherwise.
    std::optional<int> exitStatus(bool confirmed);

private:
    int fd_{-1};
    pid_t pid_{-1};
};

// Private temporary directory of one session, removed with its contents.
class SessionDirectory {
public:
    SessionDirectory() = default;
    ~SessionDirectory();
    SessionDirectory(const SessionDirectory&) = delete;
    SessionDirectory& operator=(const SessionDirectory&) = delete;

    const std::string& create();
    std::filesystem::path inputPath() const { return std::filesystem::path(path_) / "entrada.bin"; }

private:
    std::string path_;
};

}
