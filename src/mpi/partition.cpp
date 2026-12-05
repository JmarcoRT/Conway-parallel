#include "mpi/partition.hpp"

#include <algorithm>
#include <numeric>
#include <stdexcept>

namespace conway::mpi {

RowPartition partition_rows(std::size_t globalHeight, int size, int rank) {
    if (size < 1) {
        throw std::invalid_argument("partition_rows: size debe ser >= 1");
    }
    if (rank < 0 || rank >= size) {
        throw std::invalid_argument("partition_rows: rank fuera de [0, size)");
    }

    const std::size_t p     = static_cast<std::size_t>(size);
    const std::size_t r     = static_cast<std::size_t>(rank);
    const std::size_t base  = globalHeight / p;
    const std::size_t extra = globalHeight % p;

    RowPartition part;
    part.rank         = rank;
    part.size         = size;
    part.globalHeight = globalHeight;
    part.rowCount     = base + (r < extra ? 1 : 0);
    part.firstRow     = r * base + std::min(r, extra);
    return part;
}

std::vector<RowPartition> partition_rows_weighted(std::size_t globalHeight,
                                                  std::span<const std::uint64_t> weights) {
    if (weights.empty() || std::any_of(weights.begin(), weights.end(),
                                       [](auto weight) { return weight == 0 || weight > maxRowWeight; })) {
        throw std::invalid_argument("partition_rows_weighted: pesos invalidos");
    }
    const auto size = static_cast<int>(weights.size());
    std::vector<RowPartition> slices;
    for (int rank = 0; rank < size; ++rank) slices.push_back(partition_rows(globalHeight, size, rank));
    if (globalHeight < weights.size()) return slices;

    const auto total = std::accumulate(weights.begin(), weights.end(), std::uint64_t{0});
    std::vector<std::size_t> rows(weights.size());
    std::vector<std::uint64_t> remainders(weights.size());
    std::size_t assigned = 0;
    for (std::size_t i = 0; i < weights.size(); ++i) {
        const auto share = static_cast<std::uint64_t>(globalHeight) * weights[i];
        rows[i] = static_cast<std::size_t>(share / total);
        remainders[i] = share % total;
        assigned += rows[i];
    }
    // Las filas sobrantes van a los mayores restos (a igualdad, al rank menor).
    std::vector<std::size_t> order(weights.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(),
                     [&](auto a, auto b) { return remainders[a] > remainders[b]; });
    for (std::size_t i = 0; assigned < globalHeight; ++i, ++assigned) ++rows[order[i]];
    for (auto& count : rows) {
        if (count) continue;
        --*std::max_element(rows.begin(), rows.end());
        count = 1;
    }

    std::size_t first = 0;
    for (std::size_t i = 0; i < slices.size(); ++i) {
        slices[i].firstRow = first;
        slices[i].rowCount = rows[i];
        slices[i].weighted = true;
        first += rows[i];
    }
    return slices;
}

}
