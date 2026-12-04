#pragma once

#include "local_run_view.hpp"

#include <ftxui/dom/elements.hpp>
#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

namespace conway::app {

// Decorative board of the home screen. It wraps around its edges so that it
// keeps moving; it is not one of the engines.
class LifeBackdrop {
public:
    static constexpr auto period = std::chrono::milliseconds(220);

    // Restarts when the scene or the size changes, then advances with the clock.
    ftxui::Element render(int scene, int columns, int rows, std::chrono::steady_clock::time_point now,
                          bool color, bool ascii);

private:
    void seed();
    void step();

    int scene_{-1}, width_{}, height_{}, age_{}, quiet_{};
    std::chrono::steady_clock::time_point advanced_{};
    std::vector<char> cells_, previous_;
    std::mt19937 random_{42};
};

// One engine of an exported benchmark.
struct ResultLine {
    std::string name;
    double milliseconds{}, speedup{};
    bool estimated{};
};

struct ResultCard {
    std::string title;
    std::vector<ResultLine> lines;
};

// Newest exported benchmarks of a folder, one per origin; empty without exports.
class ExportedResults {
public:
    // Reads the folder again at most every few seconds.
    const std::vector<ResultCard>& read(const std::filesystem::path& folder);
    const std::string& gpu() const { return gpu_; }

private:
    std::chrono::steady_clock::time_point last_{};
    std::vector<ResultCard> cards_;
    std::string gpu_;
};

std::string processorName();

ftxui::Element equipmentCard(const MachineMonitor& machine, const std::string& processor,
                             const std::string& gpu, int width, int height);
ftxui::Element resultsCard(const std::vector<ResultCard>& cards, int width, int height);
// Animated board and a short explanation of the highlighted menu entry.
ftxui::Element previewCard(LifeBackdrop& life, int selection, const std::string& label, int width, int height);

}
