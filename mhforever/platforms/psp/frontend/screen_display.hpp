#pragma once

// How much of the game's display is drawn over its world (LiveSettings::screen_display, Frontend::set_screen_display): for
// pictures of the game. The game's dialogs, menus and loading screens and the in-game menu are drawn at every step, so nobody
// is stuck. HudLayout (hud_layout.hpp) tells the display's pieces.

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

namespace mhf::psp {

enum class ScreenDisplay : int {
    all,        // as the game draws it
    no_names,   // without the names over the hunters' heads
    names_only, // nothing but the names over the heads
    off,        // the 3D world alone
};
inline constexpr std::array<std::string_view, 4> kScreenDisplayNames{"all", "no-names", "names-only", "off"}; // --screen-display

[[nodiscard]] constexpr std::optional<ScreenDisplay> parse_screen_display(std::string_view name) {
    for (std::size_t i = 0; i < kScreenDisplayNames.size(); ++i) {
        if (kScreenDisplayNames[i] == name) return static_cast<ScreenDisplay>(i);
    }
    return std::nullopt;
}
// What the settings keep: a game started without its display would look broken, so those two last until it ends.
[[nodiscard]] constexpr ScreenDisplay kept_screen_display(ScreenDisplay d) { return d == ScreenDisplay::no_names ? d : ScreenDisplay::all; }
// Whether what is no name is drawn: the game's display, and the figures and panels this program adds to it.
[[nodiscard]] constexpr bool shows_display(ScreenDisplay d) { return d == ScreenDisplay::all || d == ScreenDisplay::no_names; }
[[nodiscard]] constexpr bool shows_names(ScreenDisplay d) { return d == ScreenDisplay::all || d == ScreenDisplay::names_only; }

} // namespace mhf::psp
