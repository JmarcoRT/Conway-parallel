#pragma once

#include <cstdint>

namespace conway::cluster {

// Cells per millisecond this node evolves with its current OpenMP threads.
std::uint64_t measure_capacity();

}
