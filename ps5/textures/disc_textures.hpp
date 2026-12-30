// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Every texture on the player's disc: the TMH images in its DATA.BIN, each once, with the names a texture pack calls it by.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace mhf::ps5 {

struct DiscTexture {
    std::uint32_t width{}, height{};
    std::uint32_t field_width{}, field_height{}; // the texture the game has it in, powers of two: the picture is its upper left part
    bool eight_bits{};                  // else four to a texel
    std::vector<std::uint8_t> texels;   // indices, as the game has them (in blocks of 16 bytes by 8 rows)
    std::vector<std::uint32_t> palette; // RGBA8888
    std::vector<std::string> names;     // the pack's keys, 24 hex digits each, for any address
    std::uint32_t file{};               // of DATA.BIN
    bool alone{};                       // from a file that is nothing but textures: menus, the display, maps. Its sides do not go on at the other end.
    bool follows{};                     // its key takes in what lies behind the palette

    [[nodiscard]] std::vector<std::uint32_t> pixels() const; // RGBA8888, row by row
};

// Not what is only a few texels wide.
[[nodiscard]] bool worth_sharpening(const DiscTexture &texture);

// False when the image cannot be read, has no such file, or `go_on` says no (done, total: files).
[[nodiscard]] bool read_disc_textures(const std::filesystem::path &image, const std::filesystem::path &executable, std::vector<DiscTexture> &out,
                                      const std::function<bool(std::uint64_t, std::uint64_t)> &go_on);

} // namespace mhf::ps5
