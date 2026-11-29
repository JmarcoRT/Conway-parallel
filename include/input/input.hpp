#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct InputData {
    std::size_t width;
    std::size_t height;
    std::vector<std::uint8_t> cells;
};

// Runs after validating the header and before reserving any board cells.
using InputPreflight = std::function<void(std::size_t width, std::size_t height)>;
InputData loadInput(const std::string& path, const InputPreflight& preflight = {});
