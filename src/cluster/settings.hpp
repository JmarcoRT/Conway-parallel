#pragma once

#include <cstddef>

namespace conway::cluster {

inline constexpr std::size_t distributionBlockBytes = 4096;
inline constexpr std::size_t benchmarkWindowBlocks = 8, maxWindowBlocks = 32;
inline constexpr std::size_t defaultHaloDepth = 16, maxHaloDepth = 1024;

// CONWAY_CLUSTER_BENCH_WINDOW: blocks sent before waiting for an acknowledgement.
std::size_t transfer_window();

// CONWAY_PROGRESS=0 restores the previous batch exactly: no live progress and no
// compute/halo stamps unless CONWAY_CLUSTER_BENCH_DIAG=1 asks for them.
bool progress_enabled();

// CONWAY_CLUSTER_HALO_DEPTH. 0 = original loop (two Sendrecv per generation);
// k >= 1 = ghost zones of k rows exchanged once every k generations. Rank 0
// decides for the whole group.
std::size_t halo_depth();

}
