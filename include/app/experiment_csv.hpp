#pragma once

#include "app/experiment_metadata.hpp"
#include <filesystem>
#include <ostream>

namespace conway::app {

struct CsvExportPaths {
    std::filesystem::path samples;
    std::filesystem::path summary;
    std::filesystem::path metadata;
    std::filesystem::path ranks; // Distributed cluster studies only; empty otherwise.
};

// ranks.csv: one row per measured distributed MPI sample and rank, with P, the
// sample's stage times (distribution, simulation, collection) and the rank's
// own compute, halo and transfer times. Returns false (writes nothing) when the
// study has no per-rank timings.
bool writeRankTimingsCsv(const ExperimentalStudy& study, const std::string& studyId, std::ostream& output);

// CSV v1 for legacy local results, v2 for CPU/MPI studies, v3 with CUDA,
// and v4 with MPI + OpenMP. UTF-8, comma separator, CRLF records and
// round-trip double precision.
// Context is combined with the supplied result; no experiment/statistics rerun.
void writeExperimentCsv(const ExperimentResult& result, const ExperimentContext& context,
                        std::ostream& samples, std::ostream& summary, std::ostream& metadata);
void writeExperimentCsv(const ScalingResult& result, const ExperimentContext& context,
                        std::ostream& samples, std::ostream& summary, std::ostream& metadata);

// Creates one NEW directory, with an existing parent. Existing destinations are
// always rejected. Partial files are removed best-effort after writing failures.
CsvExportPaths exportExperimentCsv(const ExperimentResult& result, const ExperimentContext& context,
                                   const std::filesystem::path& directory);
CsvExportPaths exportExperimentCsv(const ScalingResult& result, const ExperimentContext& context,
                                   const std::filesystem::path& directory);

} // namespace conway::app
