#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
// Shows the software renderer's picture: each frame (ABGR8888, the PSP's 480x272) is copied into an image and blitted,
// letterboxed, onto the display. On the PS5 the display is RADV's VK_KHR_display on VideoOut (one display, one plane,
// FIFO only, BGRA8; openmcm2-ps5 sys/src/gpu.rs and PS5_Vulkan tests/videoout verified that on hardware). For tests on
// the PC the target is an offscreen image (lavapipe) that can be read back.
//
// Plain Vulkan 1.1 with transfer commands only: no shaders, no pipelines, nothing to compile on the console.

#include <atomic>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mhf::ps5 {

// Where a picture of `src_w` x `src_h` goes on a target of `dst_w` x `dst_h`: as large as fits with its shape kept,
// centred (whole pixels).
struct Rect {
    int x{}, y{}, w{}, h{};
};
[[nodiscard]] Rect fit_rect(int src_w, int src_h, int dst_w, int dst_h);

// The display mode to use: the refresh closest to 59.94 Hz first (the PSP's vblank, so FIFO paces the game evenly),
// then the size closest to the one wanted. Returns the index into `modes`, -1 for none.
struct ModeInfo {
    int width{}, height{};
    std::uint32_t refresh_mhz{};
};
// The mode whose refresh is nearest to want_mhz (59.94 Hz by default), then the size nearest to want_w x want_h.
[[nodiscard]] int choose_mode(const std::vector<ModeInfo> &modes, int want_w, int want_h, std::uint32_t want_mhz = 59940);

// Whether the display takes HDR10, as the driver says once the first presenter is open; -1 before that.
inline std::atomic<int> display_takes_hdr{-1};

class VkPresenter {
public:
    struct Options {
        bool display = true;            // VK_KHR_display; false: an offscreen target of target_w x target_h
        int target_w = 1920, target_h = 1080; // offscreen size; for the display, the mode wanted (closest is taken)
        std::uint32_t want_mhz = 59940;
        bool linear = true;             // linear scaling (false: nearest)
        const char *app_name = "MHForever";
    };
    using Log = std::function<void(const std::string &)>;

    VkPresenter();
    ~VkPresenter();
    VkPresenter(const VkPresenter &) = delete;
    VkPresenter &operator=(const VkPresenter &) = delete;

    // `gipa` is vkGetInstanceProcAddr (on the PS5: RADV's vk_icdGetInstanceProcAddr, linked in statically).
    bool open(PFN_vkGetInstanceProcAddr gipa, const Options &options, Log log);
    // Shows one picture (`stride` pixels per row). False when the device is lost; the caller may stop presenting.
    bool present(const std::uint32_t *abgr, int width, int height, int stride);
    void close();

    [[nodiscard]] int target_width() const;
    [[nodiscard]] int target_height() const;
    [[nodiscard]] std::uint32_t refresh_millihertz() const; // the display mode's (0 offscreen)
    // Offscreen only: the target's pixels after the last present, as 0xAARRGGBB (BGRA8 in memory).
    [[nodiscard]] std::vector<std::uint32_t> read_target();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace mhf::ps5
