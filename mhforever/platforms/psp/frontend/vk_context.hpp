#pragma once

// The Vulkan device of the Vulkan renderer, and the swapchain of the window it shows its pictures in (issue #216).
//
// Made from what the host gives (host::VulkanWindow): its vkGetInstanceProcAddr and a function making the window's
// surface. Without a window (tests) there is no surface and no swapchain. Vulkan 1.1 and VK_KHR_swapchain are the
// baseline (lavapipe, the Steam Deck, older GPUs, Android later).

#include "pipeline_cache_file.hpp"
#include "shadow_load.hpp"
#include "vk_api.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace mhf::psp::vk {

struct WindowHooks {
    PFN_vkGetInstanceProcAddr get_instance_proc_addr{};
    std::vector<std::string> instance_extensions; // what create_surface needs (none without a window)
    std::function<bool(VkInstance, VkSurfaceKHR &)> create_surface; // empty: draw off screen
    // The window's drawing area in pixels, for surfaces that leave the swapchain's size to the caller (Wayland).
    std::function<void(int &, int &)> pixel_size;
    bool hdr{}; // an HDR10 swapchain where the display offers one (--hdr)
};

// The swapchain's format among those the surface offers: with `hdr` HDR10 (10 bits, BT.2020, PQ) where it is there, else a
// plain 8-bit one. `formats` is not empty.
[[nodiscard]] VkSurfaceFormatKHR choose_surface_format(const std::vector<VkSurfaceFormatKHR> &formats, bool hdr);

class Context {
public:
    // Returns nullptr (after logging why) when no usable device is there.
    [[nodiscard]] static std::unique_ptr<Context> create(const WindowHooks &hooks);
    ~Context();
    Context(const Context &) = delete;
    Context &operator=(const Context &) = delete;

    Api api;
    VkInstance instance{};
    VkSurfaceKHR surface{};
    VkPhysicalDevice gpu{};
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceFeatures features{};
    VkPhysicalDeviceMemoryProperties memory{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t queue_family{};
    ShadowLoad shadow_load; // of all the views drawn with this GPU
    std::uint32_t timestamp_bits{}; // the queue's timestampValidBits (0: it writes no timestamps)

    // A memory type among `type_bits` with `wanted`; falls back to one without `preferred` extras. UINT32_MAX if none.
    [[nodiscard]] std::uint32_t memory_type(std::uint32_t type_bits, VkMemoryPropertyFlags wanted,
                                            VkMemoryPropertyFlags preferred = 0) const;
    [[nodiscard]] bool format_supports(VkFormat format, VkFormatFeatureFlags features, bool optimal = true) const;

    // ---- the queue, shared by everything that draws on this device (several renderers and the compositor in split
    // screen): Vulkan wants its submits, presents and waits for idle one at a time, so they all go through these.
    // `waited`: how long the others held the queue.
    VkResult submit(const VkSubmitInfo &info, VkFence fence, std::chrono::steady_clock::duration *waited = nullptr);
    VkResult present(const VkPresentInfoKHR &info);
    // Waits until the queue (the device's only one) has nothing left to do.
    void wait_idle();

    // ---- pipelines compiled in earlier runs (MHF_VK_PIPELINE_CACHE=<file>), shared by every renderer: loaded once when
    // the device is made, written when new pipelines were made (pipeline_cache_changed), at most every few seconds
    // and in the background unless `now`, and when the context goes. The driver checks that the data is its own.
    VkPipelineCache pipeline_cache{};
    void pipeline_cache_changed() { cache_dirty_.store(true, std::memory_order_relaxed); }
    void save_pipeline_cache(bool now);

    // ---- swapchain (only with a surface)
    // (Re)creates it for the surface's current size. `vsync`: FIFO; otherwise the emulated vblank paces and the
    // swapchain must not wait (MAILBOX, else IMMEDIATE, else FIFO when the driver offers nothing else).
    bool create_swapchain(bool vsync, VkExtent2D wanted = {});
    void destroy_swapchain();
    VkSwapchainKHR swapchain{};
    VkSurfaceFormatKHR swapchain_format{};
    // The window shows HDR: its first swapchain was an HDR10 one. The renderers then keep what of a picture glows, and
    // the Presenter converts the finished picture (vk_present.hpp). Settled before any renderer is made.
    bool hdr{};
    [[nodiscard]] bool hdr10() const { return swapchain_format.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT; }
    VkExtent2D swapchain_extent{};
    VkImageUsageFlags swapchain_usage{};
    VkPresentModeKHR present_mode{};
    std::vector<VkImage> swapchain_images;

private:
    Context() = default;
    bool create_instance(const WindowHooks &hooks);
    bool pick_device();
    bool create_device();
    void create_pipeline_cache();
    bool hdr_wanted_{}; // until the first swapchain is made, and after it if that is an HDR10 one
    [[nodiscard]] bool has_device_extension(VkPhysicalDevice candidate, const char *name) const;

    [[nodiscard]] std::unique_lock<std::mutex> lock_queue();
    std::mutex queue_mutex_;
    std::mutex cache_mutex_;
    std::atomic<bool> cache_dirty_{};
    std::string cache_path_;
    std::chrono::steady_clock::time_point cache_saved_{};
    PipelineCacheWriter cache_writer_;
};

// Logs "[vulkan] <what> failed: <result>" and returns false when `result` is an error.
bool check(VkResult result, const char *what);

} // namespace mhf::psp::vk
