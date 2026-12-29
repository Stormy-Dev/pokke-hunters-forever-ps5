// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The game's original icon for the home screen's tile, made on the console from the player's own texture pack: a square of the
// pack's picture behind the menus, and over it the game's logo, cut out of the pack's title picture, with a soft shadow. Both are
// found by the textures they stand for (the pack's ini), not by their files' names. Nothing of it is in the package. Without such a
// pack, or when the logo cannot be cut out well, there is no such icon and the app's own stays. tile_refresh.hpp brings it to the tile.

#include "texture_images.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace mhf::ps5 {

constexpr int kTileIconSize = 512;

// The icon from the pack's two pictures, whatever their size (both show the whole screen, 480:272). `title` is let go as soon as it has
// been used. Nothing when they do not fit; `note` says why, or how much of the title picture the logo is and how much memory it took.
std::optional<psp::textures::Image> compose_original_icon(psp::textures::Image background, psp::textures::Image title, std::string &note);

// Whether the pack (a folder or a ZIP file) has both pictures. It decodes nothing.
bool pack_has_icon(const std::filesystem::path &pack, const std::string &disc);

// The icon as a PNG; empty without one. Made once: it is kept as original-icon.png in `keep`, with original-icon.txt for what it was made
// from (also when that gave none), and made again when the pack's files are others. `note` says what happened, for the log: no file names.
std::string original_icon(const std::filesystem::path &pack, const std::string &disc, const std::filesystem::path &keep, std::string &note);

} // namespace mhf::ps5
