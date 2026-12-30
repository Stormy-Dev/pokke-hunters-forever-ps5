// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Makes pictures four times as large with 4x-PBRify_RPLKSRd_V3 (Kim2091, CC0; model/README.md), a network trained on game textures, on the
// graphics processor through Vulkan compute.

#include <vulkan/vulkan.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace mhf::ps5 {

class UpscaleNet {
public:
    // nullptr with `error` when the model or what the graphics processor must be able to do is not there.
    static std::unique_ptr<UpscaleNet> open(PFN_vkGetInstanceProcAddr gipa, const std::filesystem::path &model, std::string &error);
    virtual ~UpscaleNet() = default;
    // `pictures` of width x height one after the other in `rgb` (three bytes a texel); `out` gets them four times as wide and high.
    // Both sizes are at least 1; at most max_texels() texels in all. False when the graphics processor failed: then it stays unusable.
    [[nodiscard]] virtual bool run(std::span<const std::uint8_t> rgb, std::uint32_t width, std::uint32_t height, std::uint32_t pictures,
                                   std::vector<std::uint8_t> &out, std::string &error) = 0;
    // At most this many texels in one run(); fewer while the game plays, where one run is one picture's piece.
    [[nodiscard]] virtual std::uint32_t max_texels() const = 0;
    // While the game plays: each step of the network goes to the graphics processor alone, about a millisecond's work, and after it nothing
    // for `rest` times as long, asked after each. The two share one queue: longer work would make the game's pictures late. Empty: at full speed.
    virtual void pace(std::function<float()> rest) = 0;
    // The longest step since the last call, in microseconds.
    [[nodiscard]] virtual std::uint32_t longest() = 0;
    [[nodiscard]] virtual std::string device() const = 0;
};

} // namespace mhf::ps5
