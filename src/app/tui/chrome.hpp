#pragma once

#include "interactive_state.hpp"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

#include <cstddef>
#include <string>

namespace conway::app {

// Title, context bar and the shared framing of every screen.
bool colorsEnabled();
std::string engineName(Engine engine);
std::string activePattern(const InteractiveState& state);
ftxui::Color identityCyan();
ftxui::Element heading(std::string label);
ftxui::Element renderAppTitle(bool expanded, bool large);
// Screens full of working content (dense) keep the small title on short windows.
ftxui::Element renderAppHeader(std::size_t width, std::size_t height, bool dense);
std::string fitContextLabel(const std::string& label, std::size_t columns);
ftxui::Element renderContextBar(const InteractiveState& state, std::size_t width);
ftxui::Element panel(std::string title, ftxui::Element body);

}
