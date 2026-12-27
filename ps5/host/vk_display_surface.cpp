// SPDX-License-Identifier: GPL-3.0-or-later
#include "vk_display_surface.hpp"

#include "vk_presenter.hpp" // choose_mode

#include <algorithm>
#include <cstdio>
#include <vector>

namespace mhf::ps5 {

bool create_display_surface(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, int want_w, int want_h,
                            std::uint32_t want_mhz, DisplaySurface &out) {
#define LOAD(name) const auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name))
    LOAD(vkEnumeratePhysicalDevices);
    LOAD(vkGetPhysicalDeviceDisplayPropertiesKHR);
    LOAD(vkGetPhysicalDeviceDisplayPlanePropertiesKHR);
    LOAD(vkGetDisplayPlaneSupportedDisplaysKHR);
    LOAD(vkGetDisplayModePropertiesKHR);
    LOAD(vkCreateDisplayPlaneSurfaceKHR);
#undef LOAD
    if (vkEnumeratePhysicalDevices == nullptr || vkGetPhysicalDeviceDisplayPropertiesKHR == nullptr ||
        vkCreateDisplayPlaneSurfaceKHR == nullptr) {
        std::fprintf(stderr, "[ps5host] VK_KHR_display is missing\n");
        return false;
    }
    std::uint32_t n = 1;
    VkPhysicalDevice physical{};
    if (vkEnumeratePhysicalDevices(instance, &n, &physical) < 0 || n == 0) return false;
    std::uint32_t count = 0;
    vkGetPhysicalDeviceDisplayPropertiesKHR(physical, &count, nullptr);
    if (count == 0) {
        std::fprintf(stderr, "[ps5host] no display\n");
        return false;
    }
    std::vector<VkDisplayPropertiesKHR> displays(count);
    vkGetPhysicalDeviceDisplayPropertiesKHR(physical, &count, displays.data());
    const VkDisplayKHR display = displays[0].display;
    std::uint32_t mode_count = 0;
    vkGetDisplayModePropertiesKHR(physical, display, &mode_count, nullptr);
    if (mode_count == 0) {
        std::fprintf(stderr, "[ps5host] the display has no modes\n");
        return false;
    }
    std::vector<VkDisplayModePropertiesKHR> modes(mode_count);
    vkGetDisplayModePropertiesKHR(physical, display, &mode_count, modes.data());
    std::vector<ModeInfo> infos;
    for (const auto &m : modes) {
        const auto &p = m.parameters;
        std::fprintf(stderr, "[ps5host]   mode %ux%u @ %u mHz\n", p.visibleRegion.width, p.visibleRegion.height, p.refreshRate);
        infos.push_back({static_cast<int>(p.visibleRegion.width), static_cast<int>(p.visibleRegion.height), p.refreshRate});
    }
    const auto &chosen = modes[static_cast<std::size_t>(std::max(0, choose_mode(infos, want_w, want_h, want_mhz)))];
    std::uint32_t plane_count = 0;
    vkGetPhysicalDeviceDisplayPlanePropertiesKHR(physical, &plane_count, nullptr);
    std::uint32_t plane = 0;
    for (std::uint32_t i = 0; i < plane_count; ++i) {
        std::uint32_t k = 0;
        vkGetDisplayPlaneSupportedDisplaysKHR(physical, i, &k, nullptr);
        std::vector<VkDisplayKHR> supported(k);
        vkGetDisplayPlaneSupportedDisplaysKHR(physical, i, &k, supported.data());
        if (std::find(supported.begin(), supported.end(), display) != supported.end()) {
            plane = i;
            break;
        }
    }
    VkDisplaySurfaceCreateInfoKHR info{};
    info.sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR;
    info.displayMode = chosen.displayMode;
    info.planeIndex = plane;
    info.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    info.globalAlpha = 1.0f;
    info.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
    info.imageExtent = chosen.parameters.visibleRegion;
    const VkResult r = vkCreateDisplayPlaneSurfaceKHR(instance, &info, nullptr, &out.surface);
    if (r != VK_SUCCESS) {
        std::fprintf(stderr, "[ps5host] vkCreateDisplayPlaneSurfaceKHR failed: %d\n", static_cast<int>(r));
        return false;
    }
    out.width = info.imageExtent.width;
    out.height = info.imageExtent.height;
    out.refresh_mhz = chosen.parameters.refreshRate;
    std::fprintf(stderr, "[ps5host] display surface %ux%u @ %u mHz on plane %u of %u\n", out.width, out.height,
                 out.refresh_mhz, plane, plane_count);
    return true;
}

} // namespace mhf::ps5
