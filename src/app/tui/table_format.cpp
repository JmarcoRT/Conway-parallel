#include "app/tui/table_format.hpp"

#include <ftxui/screen/string.hpp>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace conway::app::table {

using namespace ftxui;

std::string number(long double value) {
    if (!std::isfinite(value) || value < 0) return "N/D";
    std::ostringstream out;
    out << (((value > 0 && value < 0.001) || value >= 1e6) ? std::scientific : std::fixed)
        << std::setprecision(3) << value;
    return out.str();
}

std::string yes(bool value) { return value ? "SI" : "NO"; }

std::string range(int low, int high) {
    return std::to_string(low) + (low == high ? "" : "–" + std::to_string(high));
}

void sampleTable(Elements& rows, const std::vector<std::string>& headers,
    const std::vector<std::vector<std::string>>& records, int columns,
    Color accent, Color positive, const std::vector<bool>& numeric,
    int statusColumn, const std::vector<int>& rounds) {
    std::vector<int> widths;
    for (const auto& header : headers) widths.push_back(string_width(header));
    for (const auto& record : records)
        for (std::size_t i = 0; i < record.size(); ++i)
            widths[i] = std::max(widths[i], string_width(record[i]));
    int total = static_cast<int>(headers.size() - 1) * 2;
    for (int width : widths) total += width;

    const auto cellColor = [&](const std::string& cell, std::size_t column) {
        if (static_cast<int>(column) == statusColumn)
            return cell == "Correcto" ? positive : Color::RGB(235, 135, 135);
        if (cell == "N/D") return Color::RGB(224, 185, 112);
        return Color(Color::Default);
    };
    const auto line = [&](const std::vector<std::string>& cells, bool heading) {
        Elements parts;
        for (std::size_t i = 0; i < cells.size(); ++i) {
            if (i) parts.push_back(text("  "));
            const std::string padding(
                static_cast<std::size_t>(std::max(0, widths[i] - string_width(cells[i]))), ' ');
            auto cell = text(numeric[i] ? padding + cells[i] : cells[i] + padding);
            parts.push_back(heading ? cell | bold | color(accent)
                                    : cell | color(cellColor(cells[i], i)));
        }
        rows.push_back(hbox(std::move(parts)));
    };

    const bool wide = total <= std::max(1, columns - 2);
    if (wide) {
        line(headers, true);
        rows.push_back(separator() | dim | size(WIDTH, EQUAL, total));
    }
    for (std::size_t r = 0; r < records.size(); ++r) {
        if (r && (!wide || rounds.empty() || rounds[r] != rounds[r - 1])) rows.push_back(text(" "));
        if (wide) {
            line(records[r], false);
        } else {
            for (std::size_t i = 0; i < records[r].size(); ++i)
                rows.push_back(paragraph(headers[i] + ": " + records[r][i]) |
                               color(cellColor(records[r][i], i)));
        }
    }
}

}
