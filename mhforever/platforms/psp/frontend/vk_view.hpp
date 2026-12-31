#pragma once

// A picture of its own for one renderer in split screen: where vk::Presenter puts a renderer's pictures in the window,
// this keeps them in a ring of four RGBA8 images of a given size (the player's part of the window) for the compositor
// (vk_compositor.hpp) to put together. The renderer records the same letterboxed presentation pass into it; present()
// publishes the picture once its submit was made (picture_slots.hpp).
//
// Synchronisation without semaphores, all on the context's one queue: the pass ends with the picture ready to be sampled
// (and copied) by what is submitted after it, and begins by waiting for whatever read the slot before. The compositor
// latches a picture only after it was published, so its submit comes after the one that drew it.
//
// Lifetime: destroyed only after the renderer drawing into it is gone (its destructor waits for its own frames) and no
// compositor holds a picture of it any more (Compositor::stop).

#include "picture_slots.hpp"
#include "vk_present.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace mhf::psp::vk {

class ViewTarget final : public PictureTarget {
public:
    // Returns nullptr (after logging why) when the images cannot be made.
    [[nodiscard]] static std::unique_ptr<ViewTarget> create(Context &context, std::uint32_t width, std::uint32_t height);
    ~ViewTarget() override;
    ViewTarget(const ViewTarget &) = delete;
    ViewTarget &operator=(const ViewTarget &) = delete;

    [[nodiscard]] VkDescriptorSetLayout set_layout() const override { return pass_.set_layout; }
    [[nodiscard]] VkSampler sampler(bool linear) const override { return pass_.samplers[linear ? 1 : 0]; }
    [[nodiscard]] VkExtent2D extent() const override { return extent_; }
    // A slot neither the latest nor held; `acquired` is not signalled (rendered() is VK_NULL_HANDLE). Never waits.
    bool acquire(VkSemaphore acquired, std::uint32_t &index) override;
    void record(VkCommandBuffer cmd, std::uint32_t index, const Layer *layers, std::size_t count) override;
    [[nodiscard]] VkSemaphore rendered(std::uint32_t) const override { return VK_NULL_HANDLE; }
    void meant(std::chrono::steady_clock::time_point when) override { meant_ = when; }
    // Publishes the picture: it becomes the latest. Call it after the submit that drew it.
    bool present(std::uint32_t index) override;

    // ---- for the compositor
    struct Picture {
        int slot = -1; // -1: nothing published yet
        std::uint64_t serial = 0;
        PictureSlots::Clock::time_point published{};
        VkImage image{};
        VkImageView view{}; // in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        bool glow{}; // for an HDR display: its alpha says what glows (PictureLayer::own_glow)
    };
    // Holds the latest picture: it is not drawn into again before release(slot), which may only be called once the GPU
    // is done with everything submitted that reads it.
    Picture latch() { return picture(slots_.latch()); }
    // The compositor's, for `now`.
    Picture latch(PictureOrder order, PictureSlots::Clock::time_point now) { return picture(slots_.latch(order, now)); }
    void release(int slot) { slots_.release(slot); }
    [[nodiscard]] std::uint64_t serial() const { return slots_.serial(); }
    [[nodiscard]] VkImageView view(int slot) const { return images_[static_cast<std::size_t>(slot)].view; }
    // Called on the renderer's thread after each picture published (the compositor wakes up). Empty: none.
    void set_listener(std::function<void()> listener);

    // ---- a picture from memory, while no renderer draws into it (a seat waiting for its player, split screen):
    // `pixels` holds width x height RGBA8 values (R in the low byte), `stride` per row, shown 1:1 from the top left
    // (black where it is smaller than the picture). Published as a renderer's picture is; waits for the GPU. False when
    // there is no slot to draw into now or the device is lost.
    bool show(const std::uint32_t *pixels, int width, int height, int stride);

    // ---- tests and debugging: the latest picture copied out as RGBA8 (R in the low byte). Waits for the GPU. False when
    // nothing was published yet. For an HDR display the alpha is 1 less what glows (Picture::glow).
    bool read(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
    // How many ViewTargets exist now, in the whole program (a layout change must not leave any behind).
    [[nodiscard]] static int live();

private:
    ViewTarget(Context &context, std::uint32_t width, std::uint32_t height);
    bool init();

    struct Slot {
        VkImage image{};
        VkDeviceMemory memory{};
        VkImageView view{};
        VkFramebuffer framebuffer{};
        bool glow{}; // written before it is published
    };
    Context &c_;
    const Api &api_;
    VkDevice dev_;
    VkExtent2D extent_;
    PicturePass pass_;
    std::array<Slot, PictureSlots::kSlots> images_{};
    PictureSlots slots_;
    PictureSlots::Clock::time_point meant_{}; // of the next present(); the renderer's thread only
    [[nodiscard]] Picture picture(const PictureSlots::Latched &l) const;
    std::mutex listener_mutex_;
    std::function<void()> listener_;

    // show()
    bool prepare_show();
    std::mutex show_mutex_;
    VkCommandPool show_pool_{};
    VkCommandBuffer show_cmd_{};
    VkFence show_fence_{};
    VkBuffer show_buffer_{};
    VkDeviceMemory show_memory_{};
    void *show_mapped_{};

    // read()
    std::mutex read_mutex_;
    VkCommandPool read_pool_{};
    VkCommandBuffer read_cmd_{};
    VkFence read_fence_{};
    VkBuffer read_buffer_{};
    VkDeviceMemory read_memory_{};
    void *read_mapped_{};
};

// Where one player's renderer draws in split screen when the layout may change while it runs (players joining and
// leaving): the ViewTarget it points at now, which the shell may replace by another (of another size) at any time. The
// renderer takes the new one at its next acquire(), so a picture it is drawing goes wholly to the one it acquired
// from; once uses(old) is false nothing of the renderer refers to the old one any more (its GPU work may still be in
// flight: wait for the queue before destroying it). The ViewTargets belong to the shell.
class ViewSwitch final : public PictureTarget {
public:
    // Any thread. nullptr: the renderer shows nothing (its acquire fails).
    void set(ViewTarget *view);
    [[nodiscard]] ViewTarget *current() const;
    // `view` is the current one, or the one a picture is being drawn into.
    [[nodiscard]] bool uses(const ViewTarget *view) const;
    // A renderer acquired from it since reset() (a game draws there now).
    [[nodiscard]] bool drawn() const;
    void reset();
    // ViewTarget::show into the current one, only while no renderer has drawn since reset(). False otherwise.
    bool show(const std::uint32_t *pixels, int width, int height, int stride);

    [[nodiscard]] VkDescriptorSetLayout set_layout() const override;
    [[nodiscard]] VkSampler sampler(bool linear) const override;
    [[nodiscard]] VkExtent2D extent() const override;
    bool acquire(VkSemaphore acquired, std::uint32_t &index) override;
    void record(VkCommandBuffer cmd, std::uint32_t index, const Layer *layers, std::size_t count) override;
    [[nodiscard]] VkSemaphore rendered(std::uint32_t) const override { return VK_NULL_HANDLE; }
    void meant(std::chrono::steady_clock::time_point when) override;
    bool present(std::uint32_t index) override;

private:
    mutable std::mutex mutex_;
    ViewTarget *current_{};
    ViewTarget *drawing_{}; // from acquire() to present(): the renderer's thread only writes it
    bool drawn_{};
};

// Waits until everything submitted to the context's queue so far is done (an empty submit with a fence, which does not
// hold the queue while waiting): what a renderer drew into a ViewTarget it no longer uses is finished then. False when
// the device is lost.
bool wait_for_queue(Context &context);

} // namespace mhf::psp::vk
