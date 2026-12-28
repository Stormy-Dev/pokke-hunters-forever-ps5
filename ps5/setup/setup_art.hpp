// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The game's own pictures for the setup screen, read from the player's disc image while the app runs: the world map of the
// game's loading screen and the Felyne porters that dance on it (the game's own install screen shows them too). They are in
// DATA.BIN, which can be read only with the executable, so there are none before it is decrypted; until then, and
// whenever something about them is not as expected, the screen draws its own picture. Nothing of them is ever stored.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace mhf::ps5 {

struct SetupPicture {
    int width{}, height{};
    std::vector<std::uint32_t> pixels; // RGBA, R in the low byte, premultiplied
};

struct SetupArt {
    SetupPicture map;                     // 480x272
    std::array<SetupPicture, 4> porters;  // three steps of the dance, and the cheer; 64x62, feet at the bottom
};

// One picture of a TMH container (8-bit indexed, swizzled); nothing when it is not as expected.
std::optional<SetupPicture> decode_tmh(std::span<const std::uint8_t> tmh, unsigned index);

// Reads both from the disc image, with the decrypted executable. `note` says why there is none (for the log).
std::optional<SetupArt> load_setup_art(const std::filesystem::path &iso, const std::filesystem::path &executable, std::string &note);

} // namespace mhf::ps5
