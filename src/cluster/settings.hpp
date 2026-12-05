#pragma once

#include <cstddef>

namespace conway::cluster {

inline constexpr std::size_t distributionBlockBytes = 4096;
inline constexpr std::size_t benchmarkWindowBlocks = 8, maxWindowBlocks = 32;
inline constexpr std::size_t defaultHaloDepth = 16, maxHaloDepth = 1024;
inline constexpr std::size_t maxNodeThreads = 1024;

// CONWAY_CLUSTER_BENCH_WINDOW: blocks sent before waiting for an acknowledgement.
std::size_t transfer_window();

// CONWAY_PROGRESS=0 disables live progress.
bool progress_enabled();

// CONWAY_CLUSTER_HALO_DEPTH: 0 exchanges every generation. Rank 0 decides.
std::size_t halo_depth();

// CONWAY_CLUSTER_THREADS: OpenMP threads of this node; all of them by default.
int node_threads();

// CONWAY_CLUSTER_BALANCE=0 gives every node the same rows. Rank 0 decides.
bool balance_enabled();

}
