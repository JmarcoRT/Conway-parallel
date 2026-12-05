#pragma once
#include <ftxui/dom/elements.hpp>
#include <optional>
#include <string>
#include <vector>

// Formatters and table layout shared by the experiment result views.
namespace conway::app::table {

// Fixed with three decimals, scientific outside [0.001, 1e6); "N/D" if unusable.
std::string number(long double value);
std::string yes(bool value);
// "N", or "low–high" when the observations differ.
std::string range(int low, int high);

// Natural widths keep every value visible; narrow terminals use labelled records.
// Consecutive records of the same round stay together in the wide layout.
void sampleTable(ftxui::Elements& rows, const std::vector<std::string>& headers,
    const std::vector<std::vector<std::string>>& records, int columns,
    ftxui::Color accent, ftxui::Color positive, const std::vector<bool>& numeric,
    int statusColumn = -1, const std::vector<int>& rounds = {});

}
