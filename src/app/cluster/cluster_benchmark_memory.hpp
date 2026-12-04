#pragma once

#include "app/cluster/cluster_session.hpp"
#include "app/experiments/experiment_form.hpp"
#include "../experiments/experiment_input_detail.hpp"
#include "input/validated_dimensions.hpp"
#include "mpi/partition.hpp"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace conway::app::detail {

inline constexpr std::size_t kMiB = 1024u * 1024u;
inline constexpr std::size_t kDefaultClusterBenchMemMiB = 1024;
inline constexpr std::size_t kMinClusterBenchMemMiB = 64, kMaxClusterBenchMemMiB = 65536;

// CONWAY_CLUSTER_BENCH_MEM_MIB overrides the default; an invalid value is an
// error the form shows instead of silently using another limit.
inline std::size_t clusterBenchmarkBudget() {
    const char* value = std::getenv("CONWAY_CLUSTER_BENCH_MEM_MIB");
    if (!value || !*value) return kDefaultClusterBenchMemMiB * kMiB;
    std::size_t mib = 0;
    bool valid = true;
    for (const char* c = value; *c; ++c) {
        if (*c < '0' || *c > '9' || mib > kMaxClusterBenchMemMiB) { valid = false; break; }
        mib = mib * 10 + static_cast<std::size_t>(*c - '0');
    }
    if (!valid || mib < kMinClusterBenchMemMiB || mib > kMaxClusterBenchMemMiB)
        throw std::invalid_argument("CONWAY_CLUSTER_BENCH_MEM_MIB debe ser un entero de MiB entre " +
            std::to_string(kMinClusterBenchMemMiB) + " y " + std::to_string(kMaxClusterBenchMemMiB) +
            " (valor actual: «" + std::string(value).substr(0, 32) + "»).");
    return mib * kMiB;
}

// Huge boards need most of the memory of each node, so their default limit is higher.
inline constexpr std::size_t kDefaultClusterGiantMemMiB = 4096;
inline std::size_t clusterGiantBudget() {
    const char* value = std::getenv("CONWAY_CLUSTER_BENCH_MEM_MIB");
    return value && *value ? clusterBenchmarkBudget() : kDefaultClusterGiantMemMiB * kMiB;
}

inline std::size_t ceilMiB(std::size_t bytes) { return bytes / kMiB + (bytes % kMiB != 0); }

inline std::size_t suggestedBudgetMiB(std::size_t bytes) {
    const auto mib = ceilMiB(bytes);
    return std::max<std::size_t>(256, (mib + 255) / 256 * 256);
}

inline std::string budgetHint(std::size_t needed) {
    const auto suggestion = std::to_string(suggestedBudgetMiB(needed));
    return " Para subirlo, abre la app con CONWAY_CLUSTER_BENCH_MEM_MIB=" + suggestion +
           " (p. ej. CONWAY_CLUSTER_BENCH_MEM_MIB=" + suggestion + " ./build-mpich-release/conway).";
}

inline ClusterBenchmarkMemoryContext clusterMemoryContext(const ClusterState& group) {
    ClusterBenchmarkMemoryContext context{};
    context.ranks = group.members.size();
    for (const auto& member : group.members) context.weights.push_back(member.weight);
    context.cachedInputBytes = group.benchmarkInputBytes;
    context.didacticWidth = group.didacticWidth;
    context.didacticHeight = group.didacticHeight;
    if (group.result && group.result->measurement)
        context.previousSnapshotBytes = group.result->measurement->finalBoard.cells.capacity();
    return context;
}

struct ClusterBenchmarkPayload {
    std::size_t serverBytes{}, remoteBytes{};
    std::size_t maximum() const { return std::max(serverBytes, remoteBytes); }
};

inline std::size_t clusterStripeRows(std::size_t height, const ClusterBenchmarkMemoryContext& context, int rank) {
    if (context.weights.size() != context.ranks)
        return mpi::partition_rows(height, static_cast<int>(context.ranks), rank).rowCount;
    return mpi::partition_rows_weighted(height, context.weights)[rank].rowCount;
}

// Rows of the client that receives the most.
inline std::size_t clusterClientRows(std::size_t height, const ClusterBenchmarkMemoryContext& context) {
    std::size_t rows = 0;
    for (int rank = 1; rank < static_cast<int>(context.ranks); ++rank)
        rows = std::max(rows, clusterStripeRows(height, context, rank));
    return rows;
}

inline std::size_t clusterPaddedStripe(std::size_t width, std::size_t rows) {
    return checkedMultiply(2, checkedMultiply(checkedAdd(width, 2), checkedAdd(rows, 2)));
}

inline ClusterBenchmarkPayload retainedDidacticPayload(const ClusterBenchmarkMemoryContext& context) {
    const auto width = context.didacticWidth;
    const auto height = context.didacticHeight;
    if (!width || !height) return {};
    const auto server = clusterPaddedStripe(width, clusterStripeRows(height, context, 0));
    return {checkedAdd(checkedMultiply(width, height), server),
            clusterPaddedStripe(width, clusterClientRows(height, context))};
}

// A huge board only keeps each node's slice (state and ghost copy); the server
// also holds the reference board of the sequential estimate.
inline ClusterBenchmarkPayload clusterGiantPeak(std::size_t width, std::size_t height,
                                                const ClusterBenchmarkMemoryContext& context) {
    if (!giantBoardSupported(width, height))
        throw std::length_error("El tablero supera el límite de 2147483647 celdas del modo gigante.");
    const auto slice = [&](std::size_t rows) { return checkedMultiply(2, clusterPaddedStripe(width, rows)); };
    constexpr std::size_t reference = 128 * kMiB;
    const auto base = checkedAdd(checkedAdd(context.uiBytes, context.previousStudyBytes), reference);
    const ClusterBenchmarkPayload peak{
        checkedAdd(base, checkedAdd(retainedDidacticPayload(context).serverBytes,
                                    slice(clusterStripeRows(height, context, 0)))),
        checkedAdd(retainedDidacticPayload(context).remoteBytes, slice(clusterClientRows(height, context)))};
    const auto budget = clusterGiantBudget();
    if (peak.maximum() > budget)
        throw std::length_error("Tablero gigante: se estiman " + std::to_string(ceilMiB(peak.serverBytes)) +
            " MiB en el servidor y " + std::to_string(ceilMiB(peak.remoteBytes)) +
            " MiB por cliente; el límite actual es " + std::to_string(ceilMiB(budget)) + " MiB por equipo." +
            budgetHint(peak.maximum()));
    return peak;
}

inline ClusterBenchmarkPayload clusterBenchmarkPeak(std::size_t width, std::size_t height,
    std::size_t repetitions, const ClusterBenchmarkMemoryContext& context,
    std::size_t budget = clusterBenchmarkBudget()) {
    const auto shape = input::detail::validateDimensions(width, height);
    if (context.ranks < 2 || context.ranks > 1024)
        throw std::invalid_argument("El grupo MPI ya no está disponible.");
    if (isGiantBoard(width, height)) return clusterGiantPeak(width, height, context);

    const auto stripe = [&](std::size_t w, std::size_t rows) {
        return checkedAdd(checkedMultiply(w, rows), clusterPaddedStripe(w, rows));
    };
    const auto didactic = retainedDidacticPayload(context);
    const auto board = shape.cells;
    const auto fullGame = checkedMultiply(2, shape.padded);
    // Owned G0 and the previous reply can coexist throughout the comparison.
    const auto records = checkedMultiply(checkedMultiply(2, repetitions), sizeof(StudySample) + sizeof(double));
    const auto overhead = checkedAdd(128u * 1024u, records);
    const auto base = checkedAdd(checkedAdd(context.uiBytes, context.previousStudyBytes),
        checkedAdd(overhead, checkedAdd(board, std::max(board, context.previousSnapshotBytes))));
    const auto sequential = checkedAdd(checkedMultiply(2, fullGame), std::max(context.cachedInputBytes, board));
    const auto mpiBase = checkedAdd(fullGame, board);
    const auto reading = checkedAdd(mpiBase, checkedAdd(context.cachedInputBytes, board));
    const auto gathering = checkedAdd(mpiBase, checkedAdd(checkedMultiply(2, board), stripe(width, clusterStripeRows(height, context, 0))));
    const ClusterBenchmarkPayload peak{
        checkedAdd(checkedAdd(base, didactic.serverBytes), std::max({sequential, reading, gathering})),
        checkedAdd(checkedAdd(didactic.remoteBytes, stripe(width, clusterClientRows(height, context))), 128u * 1024u)};
    if (peak.maximum() > budget)
        throw std::length_error("Benchmark del clúster: se estiman " + std::to_string(ceilMiB(peak.serverBytes)) +
            " MiB en el servidor y " + std::to_string(ceilMiB(peak.remoteBytes)) +
            " MiB por cliente; el límite actual es " + std::to_string(ceilMiB(budget)) + " MiB por equipo." +
            budgetHint(peak.maximum()));
    return peak;
}

inline void validateClusterPatternLoad(std::size_t width, std::size_t height,
                                       ClusterBenchmarkMemoryContext context) {
    const auto shape = input::detail::validateDimensions(width, height);
    const auto retainedUi = context.uiBytes;
    if (isGiantBoard(width, height))
        throw std::length_error("Un patrón no puede superar el límite MPI de 64 MiB; usa un tablero generado.");
    context.uiBytes = checkedAdd(retainedUi, shape.cells);
    (void)clusterBenchmarkPeak(width, height, 1, context);
    // Loading and asynchronous preview happen before the Benchmark. The preview
    // can own the candidate, a session input, a queued input and three Games.
    const auto preview = checkedAdd(checkedMultiply(3, shape.cells), checkedMultiply(6, shape.padded));
    const auto retained = checkedAdd(checkedAdd(retainedUi, context.previousStudyBytes),
        checkedAdd(context.cachedInputBytes, context.previousSnapshotBytes));
    const auto resident = checkedAdd(retained, retainedDidacticPayload(context).serverBytes);
    const auto parsing = checkedAdd(shape.cells, checkedMultiply(2, width));
    const auto needed = checkedAdd(resident, std::max(preview, parsing));
    const auto budget = clusterBenchmarkBudget();
    if (needed > budget)
        throw std::length_error("Vista previa del patrón: se estiman " + std::to_string(ceilMiB(needed)) +
            " MiB en la PC; el límite actual es " + std::to_string(ceilMiB(budget)) + " MiB." + budgetHint(needed));
}

}
