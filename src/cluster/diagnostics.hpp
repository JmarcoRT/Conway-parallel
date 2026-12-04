#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string_view>

namespace conway::cluster {

struct BenchmarkDiagnostics {
    using Clock = std::chrono::steady_clock;

    std::uint64_t id;
    int rank;

    static bool enabled() {
        const auto* value = std::getenv("CONWAY_CLUSTER_BENCH_DIAG");
        return value && std::string_view(value) == "1";
    }

    Clock::time_point begin(const char* stage, std::uintmax_t bytes) const {
        std::clog << "[bench id=" << id << " rank=" << rank << " stage=" << stage
                  << " begin] bytes=" << bytes << std::endl;
        return Clock::now();
    }

    void end(const char* stage, Clock::time_point start, const char* error = nullptr) const {
        const double elapsedMs = milliseconds(Clock::now() - start);
        std::clog << "[bench id=" << id << " rank=" << rank << " stage=" << stage
                  << (error ? " error] ms=" : " end] ms=") << elapsedMs;
        if (error) std::clog << " error=" << error;
        std::clog << std::endl;
    }

    void peer_transferred(const char* stage, int peer, std::size_t bytes,
                          std::size_t window, Clock::time_point start) const {
        const double elapsedMs = milliseconds(Clock::now() - start);
        std::clog << "[bench id=" << id << " rank=" << rank << " stage=" << stage
                  << " peer=" << peer << "] bytes=" << bytes << " ms=" << elapsedMs
                  << " window_blocks=" << window << std::endl;
    }

    static double milliseconds(Clock::duration duration) {
        return std::chrono::duration<double, std::milli>(duration).count();
    }
};

}
