#pragma once
#include <mpi.h>
#include <cstdint>
#include <filesystem>
#include <vector>

void run_cluster_didactic(MPI_Comm comm, const std::filesystem::path& input_path,
                          const std::vector<std::uint64_t>& weights);
