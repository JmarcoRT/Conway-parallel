#include "ui/theme.hpp"

#include <ftxui/screen/string.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace conway::ui::theme {
namespace {

bool set(const char* value) { return value && *value; }

bool utf8Locale(const char* value) {
    if (!set(value)) return false;
    std::string text(value);
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
    return text.find("utf-8") != std::string::npos || text.find("utf8") != std::string::npos;
}

// Length in bytes of the UTF-8 sequence starting with `lead` (1 for invalid bytes).
std::size_t sequenceLength(unsigned char lead) {
    if (lead < 0x80) return 1;
    if ((lead >> 5) == 0x6) return 2;
    if ((lead >> 4) == 0xE) return 3;
    if ((lead >> 3) == 0x1E) return 4;
    return 1;
}

} // namespace

Theme fromEnvironment(const char* ascii, const char* lcAll, const char* lcCtype, const char* lang,
                      const char* noColor, const char* term) {
    Theme theme;
    if (set(ascii)) theme.ascii = std::string(ascii) != "0";
    else {
        // POSIX precedence: the first locale variable that is set decides.
        const char* locale = set(lcAll) ? lcAll : set(lcCtype) ? lcCtype : lang;
        theme.ascii = !utf8Locale(locale);
    }
    theme.color = !set(noColor) && set(term) && std::string(term) != "dumb";
    return theme;
}

Theme current() {
    return fromEnvironment(std::getenv("CONWAY_ASCII"), std::getenv("LC_ALL"), std::getenv("LC_CTYPE"),
                           std::getenv("LANG"), std::getenv("NO_COLOR"), std::getenv("TERM"));
}

Layout layoutFor(std::size_t columns, std::size_t rows) {
    if (columns < 80 || rows < 24) return Layout::TooSmall;
    if (columns >= 140 && rows >= 40) return Layout::Wide;
    if (columns >= 100 && rows >= 30) return Layout::Normal;
    return Layout::Compact;
}

const char* layoutName(Layout layout) {
    switch (layout) {
        case Layout::TooSmall: return "pequeño";
        case Layout::Compact: return "compacto";
        case Layout::Normal: return "normal";
        case Layout::Wide: return "amplio";
    }
    return "";
}

std::string icon(Status status, const Theme& theme) {
    switch (status) {
        case Status::Ok: return theme.ascii ? "[ok]" : "✓";
        case Status::Warning: return theme.ascii ? "[!]" : "!";
        case Status::Error: return theme.ascii ? "[x]" : "✗";
        case Status::Running: return theme.ascii ? ">" : "▶";
        case Status::Pending: return theme.ascii ? "." : "·";
        case Status::Active: return theme.ascii ? "*" : "●";
    }
    return "";
}

Tone toneOf(Status status) {
    switch (status) {
        case Status::Ok: return Tone::Ok;
        case Status::Warning: return Tone::Warning;
        case Status::Error: return Tone::Error;
        case Status::Running:
        case Status::Active: return Tone::Title;
        case Status::Pending: return Tone::Muted;
    }
    return Tone::Normal;
}

// Saturated, light tones: readable on dark backgrounds and on washed-out
// projectors. Muted stays above 50 % luminance so it never disappears.
ftxui::Color color(Tone tone) {
    switch (tone) {
        case Tone::Title: return ftxui::Color::RGB(64, 210, 235);
        case Tone::Ok: return ftxui::Color::RGB(90, 225, 120);
        case Tone::Warning: return ftxui::Color::RGB(255, 205, 60);
        case Tone::Error: return ftxui::Color::RGB(255, 100, 100);
        case Tone::Muted: return ftxui::Color::RGB(160, 168, 176);
        case Tone::Normal: return ftxui::Color::Default;
    }
    return ftxui::Color::Default;
}

ftxui::Decorator style(Tone tone, const Theme& theme) {
    const bool strong = tone == Tone::Title || tone == Tone::Warning || tone == Tone::Error;
    if (!theme.color || tone == Tone::Normal) return strong ? ftxui::bold : ftxui::nothing;
    return strong ? ftxui::bold | ftxui::color(color(tone)) : ftxui::color(color(tone));
}

std::size_t width(std::string_view text) {
    return static_cast<std::size_t>(std::max(0, ftxui::string_width(std::string(text))));
}

std::string clip(std::string_view text, std::size_t maximum, const Theme& theme) {
    if (width(text) <= maximum) return std::string(text);
    const std::string ellipsis = theme.ascii ? "~" : "…";
    if (maximum == 0) return {};
    std::string out;
    std::size_t used = 0;
    for (std::size_t i = 0; i < text.size();) {
        const auto length = std::min(sequenceLength(static_cast<unsigned char>(text[i])), text.size() - i);
        const auto glyph = text.substr(i, length);
        const auto w = width(glyph);
        if (used + w + 1 > maximum) break;  // Keep one column for the ellipsis.
        out += glyph;
        used += w;
        i += length;
    }
    return out + ellipsis;
}

ftxui::Element statusText(Status status, std::string_view text, const Theme& theme, std::size_t maximum) {
    const auto line = icon(status, theme) + " " + std::string(text);
    return ftxui::text(clip(line, maximum, theme)) | style(toneOf(status), theme);
}

std::string barText(double fraction, std::size_t cells, const Theme& theme) {
    if (!std::isfinite(fraction)) fraction = 0;
    fraction = std::clamp(fraction, 0.0, 1.0);
    const auto full = static_cast<std::size_t>(std::lround(fraction * static_cast<double>(cells)));
    std::string out;
    for (std::size_t i = 0; i < cells; ++i) out += i < full ? (theme.ascii ? "#" : "█") : (theme.ascii ? "-" : "░");
    return out;
}

ftxui::Element bar(double fraction, std::size_t cells, Tone tone, const Theme& theme) {
    return ftxui::text(barText(fraction, cells, theme)) | style(tone, theme);
}

std::string arrow(const Theme& theme) { return theme.ascii ? "->" : "→"; }

std::string duration(double milliseconds) {
    char buffer[48];
    if (!std::isfinite(milliseconds) || milliseconds < 0) return "—";
    if (milliseconds < 1000) {
        std::snprintf(buffer, sizeof buffer, "%.0f ms", milliseconds);
    } else if (milliseconds < 60000) {
        std::snprintf(buffer, sizeof buffer, "%.2f s", milliseconds / 1000);
    } else if (milliseconds < 3600000) {
        const auto seconds = static_cast<long long>(milliseconds / 1000);
        std::snprintf(buffer, sizeof buffer, "%lld min %02lld s", seconds / 60, seconds % 60);
    } else {
        const auto minutes = static_cast<long long>(milliseconds / 60000);
        std::snprintf(buffer, sizeof buffer, "%lld h %02lld min", minutes / 60, minutes % 60);
    }
    return buffer;
}

bool bellEnabled() {
    const char* value = std::getenv("CONWAY_BELL");
    return !(value && std::string(value) == "0");
}

} // namespace conway::ui::theme
