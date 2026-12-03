#pragma once

#include <cstddef>

namespace conway::app {

// One rank's own split of a distributed Benchmark attempt (cluster BENCHRANK).
// prepareMs/collectMs are that rank's distribution and gather stages; their sum
// is the time the rank spent moving the board over the network.
struct RankTiming {
    int rank{};
    std::size_t rows{};
    double computeMs{}, haloMs{}, totalMs{}, prepareMs{}, collectMs{};
    double transferMs() const { return prepareMs + collectMs; }
};

} // namespace conway::app
