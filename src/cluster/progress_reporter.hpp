#pragma once

#include "core/engines/mpi.hpp"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace conway::cluster {

// Reports the batch counters twice per second. Each line is a single write(2) and
// the main thread stays silent during the batch, so lines never interleave.
class ProgressReporter {
public:
    ProgressReporter(const core::MpiBatchProgress& progress, std::uint64_t id, int rank, std::uint64_t total);

private:
    static void report(const core::MpiBatchProgress& progress, std::uint64_t id, int rank, std::uint64_t total);

    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::jthread thread_;
};

}
