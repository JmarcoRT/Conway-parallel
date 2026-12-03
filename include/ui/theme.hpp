#pragma once

// Shared visual system for the cluster screens: colours by meaning, icons with
// an ASCII fallback, the three terminal layouts and width-safe text. Every state
// is shown as icon + text; colour only reinforces it (NO_COLOR, projectors).

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>
#include <cstddef>
#include <string>
#include <string_view>

namespace conway::ui::theme {

enum class Tone { Normal, Title, Ok, Warning, Error, Muted };
enum class Status { Ok, Warning, Error, Running, Pending, Active };
// TooSmall: below 80x24. Compact: from 80x24. Normal: from 100x30. Wide: from 140x40.
enum class Layout { TooSmall, Compact, Normal, Wide };

struct Theme {
    bool ascii{};  // CONWAY_ASCII=1, or a locale without UTF-8 (CONWAY_ASCII=0 forces UTF-8).
    bool color{true};  // NO_COLOR or TERM=dumb turn colour off.
};

// Reads the environment once per call; cheap enough for each frame.
Theme current();
// Pure decision, for tests: values of CONWAY_ASCII, LC_ALL, LC_CTYPE, LANG, NO_COLOR and TERM.
Theme fromEnvironment(const char* ascii, const char* lcAll, const char* lcCtype, const char* lang,
                      const char* noColor, const char* term);

Layout layoutFor(std::size_t columns, std::size_t rows);
const char* layoutName(Layout layout);

// ✓ ! ✗ ▶ · ●  or  [ok] [!] [x] > . *
std::string icon(Status status, const Theme& theme);
Tone toneOf(Status status);
ftxui::Color color(Tone tone);
// Colour (when enabled) plus bold for titles, warnings and errors.
ftxui::Decorator style(Tone tone, const Theme& theme);

// Visible width (UTF-8, wide glyphs) and clipping that never splits a glyph;
// clipped text ends with "…" ("~" in ASCII).
std::size_t width(std::string_view text);
std::string clip(std::string_view text, std::size_t maximum, const Theme& theme);

// Icon + text, clipped to `maximum` columns, toned by its status.
ftxui::Element statusText(Status status, std::string_view text, const Theme& theme, std::size_t maximum = 4096);
// Text bar of exactly `cells` columns: █ and ░ (# and - in ASCII).
std::string barText(double fraction, std::size_t cells, const Theme& theme);
ftxui::Element bar(double fraction, std::size_t cells, Tone tone, const Theme& theme);

// Arrow between engines in an order line: → or ->.
std::string arrow(const Theme& theme);
// Durations for people: "850 ms", "13.99 s", "2 min 05 s", "1 h 02 min".
std::string duration(double milliseconds);

// Terminal bell at the end of long work; CONWAY_BELL=0 disables it.
bool bellEnabled();

} // namespace conway::ui::theme
