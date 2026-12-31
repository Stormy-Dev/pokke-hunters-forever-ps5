// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A texture pack made on the console from the player's own disc: every texture of the game's world four times as large (upscale_net.hpp).
// One ZIP file, in PPSSPP's layout; it never leaves the console and nothing of it is in this app.

#include "status.hpp" // MHForever, platforms/psp/setup

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace mhf::ps5 {

// Makes `pictures` of width x height four times as large (UpscaleNet::run).
using Upscale = std::function<bool(std::span<const std::uint8_t> rgb, std::uint32_t width, std::uint32_t height, std::uint32_t pictures, std::vector<std::uint8_t> &out)>;

struct SharpPackJob {
    std::filesystem::path image, executable, file; // the disc, the game's program, the pack to make
    Upscale upscale;
    Upscale upscale_first;      // there: all but those in once_only.hpp go through this one, are halved and go through `upscale` too: eight times as large
    std::uint32_t max_texels{}; // UpscaleNet::max_texels()
    unsigned threads{4};        // for writing the pictures
    std::function<void(const std::string &)> log;
    std::size_t limit{};        // for tests: at most so many textures; 0: all
};

// How much room the finished pack takes (measured: 405 MB, the same textures on the US and the EU disc).
constexpr std::uint64_t kSharpPackBytes = 1'450'000'000, kSoftPackBytes = 480'000'000; // through two networks, and through one

// Step sharpen. Stopped or broken off, the next call goes on where this one ended (`file` + ".part").
[[nodiscard]] psp::setup::SetupError make_sharp_pack(const SharpPackJob &job, const psp::setup::Control &control);

} // namespace mhf::ps5
