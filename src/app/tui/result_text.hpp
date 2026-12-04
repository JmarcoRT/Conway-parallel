#pragma once

#include "app/benchmark.hpp"

#include <ftxui/dom/elements.hpp>

#include <string>

namespace conway::app {

ftxui::Element fitResultRow(ftxui::Element row, int width);
std::string benchmarkReport(const BenchmarkResult& result);

}  // namespace conway::app
