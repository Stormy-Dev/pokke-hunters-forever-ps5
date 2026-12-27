#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
// The VideoOut display as a Vulkan surface (VK_KHR_display), for MHForever's Vulkan renderer: the same mode choice as
// VkPresenter (59.94 Hz first, then the size closest to the one wanted).
#include <vulkan/vulkan.h>

#include <cstdint>

namespace mhf::ps5 {

struct DisplaySurface {
    VkSurfaceKHR surface{};
    std::uint32_t width{}, height{}, refresh_mhz{};
};

// Logs to stderr. False when there is no display (or no mode of it). want_mhz: the refresh wanted (the nearest the
// display offers is taken; VideoOut offers 119.88 Hz only to a title declaring it, on a display refreshing at it).
bool create_display_surface(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, int want_w, int want_h,
                            std::uint32_t want_mhz, DisplaySurface &out);

} // namespace mhf::ps5
