// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The home screen tile's icon, made on the console from the player's own disc image: the disc's background picture
// (PSP_GAME/PIC1.PNG, 480×272) fills a 512×512 square, darker towards the bottom, and the game's logo from the disc's
// information panel (PSP_GAME/PIC0.PNG, 310×180, its top left corner) sits over it with a soft shadow. The package
// carries a neutral icon of its own, as it carries nothing of the game; this replaces it in the title's sce_sys once
// the disc is there. The system copies sce_sys/icon0.png to the tile when it registers the app (a new registration,
// e.g. through ShadowMountPlus, shows it).

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace mhf::ps5 {

struct Rgba {
    int width = 0, height = 0;
    std::vector<std::uint8_t> pixels; // 4 bytes a pixel, top row first
};

constexpr int kTileIconSize = 512;

// The icon from the disc's two pictures; nothing without a background. `panel` may be empty (no logo then).
std::optional<Rgba> compose_tile_icon(const Rgba &background, const Rgba &panel);

// Reads the pictures from `iso`, makes the icon and writes it to `icon_png` when it differs from what is there.
// Returns whether it wrote; `note` says what happened (for the log).
bool update_tile_icon(const std::filesystem::path &iso, const std::filesystem::path &icon_png, std::string &note);

} // namespace mhf::ps5
