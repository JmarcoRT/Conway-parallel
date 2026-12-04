#pragma once

#include "app/experiments/benchmark.hpp"

#include <ftxui/dom/elements.hpp>

#include <string>

namespace conway::app {

ftxui::Element fitResultRow(ftxui::Element row, int width);
std::string benchmarkReport(const BenchmarkResult& result);

}
