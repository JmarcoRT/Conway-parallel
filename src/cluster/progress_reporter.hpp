#pragma once

#include "core/engines/mpi.hpp"

#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>

namespace conway::cluster {

// Reads the batch's atomic counters twice per second while it runs and writes
// one whole line per report with a single write(2). The main thread does not
// write to stdout while the batch runs, so lines never interleave.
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
