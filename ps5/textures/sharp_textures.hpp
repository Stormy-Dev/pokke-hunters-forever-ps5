// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "setup_flow.hpp"

#include <vulkan/vulkan.h>

#include <functional>
#include <memory>
#include <string>

namespace mhf::ps5 {

// The setup's way to sharpen the disc's textures: the network (upscale_net.hpp) and the pack made with it (sharp_pack.hpp).
// `model`: the network's file. nullptr when it is not there. `gipa`: without it the console's own.
[[nodiscard]] std::unique_ptr<SharpTextures> sharp_textures(SharpStrength strength, const std::filesystem::path &model, std::function<void(const std::string &)> log, PFN_vkGetInstanceProcAddr gipa = nullptr);

} // namespace mhf::ps5
