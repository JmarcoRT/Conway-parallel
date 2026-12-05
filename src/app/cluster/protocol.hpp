#pragma once

#include "app/cluster/cluster_session.hpp"

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace conway::app::cluster {

template<class T = int>
std::optional<T> number(std::string_view text) {
    T value;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return {};
    return value;
}

std::vector<std::string> fields(std::string_view line);

std::string prepareCommand(ClusterSession::Operation& operation, std::uint64_t id,
                           const std::filesystem::path& path);

// BENCHRANK id rank rows compute halo total prepare collect, in rank order.
RankTiming readRankTiming(const std::vector<std::string>& data, std::size_t expectedRank);
// BENCHED line plus the final board left next to the input; removes that file.
ClusterMeasurement readMeasurement(const std::vector<std::string>& data, const std::filesystem::path& path);
// GIANTED line: times and the digest of a board that stayed in the nodes.
ClusterMeasurement readGiantMeasurement(const std::vector<std::string>& data);

}
