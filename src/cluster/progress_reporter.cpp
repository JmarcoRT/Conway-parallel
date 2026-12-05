#include "progress_reporter.hpp"

#include <chrono>
#include <sstream>
#include <string>
#include <unistd.h>

namespace conway::cluster {

ProgressReporter::ProgressReporter(const core::MpiBatchProgress& progress, std::uint64_t id, int rank, std::uint64_t total)
    : thread_([&progress, id, rank, total, this](std::stop_token stop) {
          std::unique_lock lock(mutex_);
          while (!wake_.wait_for(lock, stop, std::chrono::milliseconds(500), [] { return false; })) {
              if (stop.stop_requested()) break;
              report(progress, id, rank, total);
          }
      }) {}

void ProgressReporter::report(const core::MpiBatchProgress& progress, std::uint64_t id, int rank, std::uint64_t total) {
    const auto done = progress.generations.load(std::memory_order_relaxed);
    const auto compute = progress.computeUs.load(std::memory_order_relaxed) / 1000;
    const auto halo = progress.haloUs.load(std::memory_order_relaxed) / 1000;
    std::ostringstream line;
    if (rank == 0)
        line << "PROGRESS\t" << id << '\t' << done << '\t' << total << '\t' << compute << '\t' << halo << '\n';
    else
        line << "Benchmark #" << id << ": avance " << done << '/' << total << " cómputo " << compute
             << " ms, halo " << halo << " ms\n";
    const auto text = line.str();
    [[maybe_unused]] const auto written = ::write(STDOUT_FILENO, text.data(), text.size());
}

}
