#pragma once

// Puts pictures in the window through the Vulkan swapchain (issue #216): each one letterboxed to its shape, the first
// opaque over black, the rest (an overlay) blended over it.
//
// A renderer draws into a vk::PictureTarget: the window (vk::Presenter, here) or, in split screen, a picture of its own
// that the compositor puts in the window (vk::ViewTarget, vk_view.hpp).
//
// Two ways to use the window. A renderer that records its own command buffers acquires an image, records the presentation pass
// into its own command buffer, submits it signalling rendered(index) and presents. A caller with a picture in memory
// (the software renderer's 480x272 frame) only calls show(), which does all of that with its own command buffers.
// The swapchain is never waited for: pacing comes from the emulated vblank (MAILBOX or IMMEDIATE, FIFO when the
// driver offers nothing else).

#include "hdr_color.hpp"
#include "vk_context.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace mhf::psp::vk {

// One picture of the presentation pass.
struct PictureLayer {
    VkDescriptorSet set{}; // the picture with one of sampler(), allocated with set_layout()
    float uv_max[2]{1.0f, 1.0f}; // the part of it shown (from the top left)
    float aspect = 480.0f / 272.0f; // the shape it is letterboxed to in the window
    float alpha = -1.0f; // < 0: opaque; otherwise a premultiplied overlay faded to this much
    VkRect2D area{}; // where in the target it is letterboxed (an empty extent: all of it)
    bool fill{}; // no picture: `area` is filled with `color` (a border)
    float color[4]{};
    // For an HDR display (Context::hdr), of an opaque picture: how much each part of it glows (r, 0 to 1), as `set`; or it
    // has that in its own alpha (1 less it), as a player's picture in split screen does (vk::ViewTarget).
    VkDescriptorSet glow{};
    bool own_glow{};
};

// Where a renderer's pictures go: acquire an image, record the presentation pass into it, submit that command buffer
// (signalling rendered(index) unless that is VK_NULL_HANDLE) and present it.
class PictureTarget {
public:
    using Layer = PictureLayer;
    virtual ~PictureTarget() = default;

    [[nodiscard]] virtual VkDescriptorSetLayout set_layout() const = 0;
    [[nodiscard]] virtual VkSampler sampler(bool linear) const = 0;
    // The size of the image record() draws into (after acquire).
    [[nodiscard]] virtual VkExtent2D extent() const = 0;
    // The next image to draw into. When rendered(index) is not VK_NULL_HANDLE, `acquired` is signalled once it can be
    // drawn into and the submit must wait for it. False when there is none to draw into now: show nothing this time.
    virtual bool acquire(VkSemaphore acquired, std::uint32_t &index) = 0;
    // Records the presentation pass into `cmd` (outside any render pass).
    virtual void record(VkCommandBuffer cmd, std::uint32_t index, const Layer *layers, std::size_t count) = 0;
    // What the submit of that command buffer must signal, and present() waits for (VK_NULL_HANDLE: nothing).
    [[nodiscard]] virtual VkSemaphore rendered(std::uint32_t index) const = 0;
    // Hands the image on, once the command buffer drawing it was submitted. False when the device is lost.
    virtual bool present(std::uint32_t index) = 0;
    // Before present: when that picture was meant to show, where whoever shows it can wait for that (none: as it comes).
    virtual void meant(std::chrono::steady_clock::time_point) {}
};

// The presentation pass both kinds of target record: pictures letterboxed into a colour image cleared to black.
class PicturePass {
public:
    // `final_layout` and `dependencies` say what follows the pass. For an HDR display what glows is kept in the alpha:
    // 1 less it, so that what is blended over it takes it away.
    bool init(Context &context, VkFormat format, VkImageLayout final_layout, const VkSubpassDependency *dependencies,
              std::uint32_t dependency_count);
    void destroy();
    void record(VkCommandBuffer cmd, VkFramebuffer framebuffer, VkExtent2D extent, const PictureLayer *layers,
                std::size_t count) const;

    VkRenderPass pass{};
    VkDescriptorSetLayout set_layout{};
    std::array<VkSampler, 2> samplers{}; // nearest, linear; both clamp to the edge

private:
    VkPipeline make_pipeline(bool blend, bool glow = false);
    const Api *api_{};
    VkDevice dev_{};
    VkPipelineLayout layout_{}, glow_layout_{};
    VkShaderModule vs_{}, fs_{}, glow_fs_{};
    VkPipeline opaque_{}, blended_{}, glow_{}; // the last only for an HDR display
};

// The finished picture (RGBA8 at the window's size, what glows in its alpha) converted for an HDR10 display: the one place
// where that happens (vk_shaders/hdr_out.frag). MHF_HDR_WHITE and MHF_HDR_FIRE=<nits> change the two brightnesses.
class HdrPass {
public:
    // `set_layout`: one image, as PicturePass::set_layout. `pq` false: the picture goes out as it is.
    bool init(Context &context, VkFormat format, bool pq, VkDescriptorSetLayout set_layout, VkImageLayout final_layout,
              const VkSubpassDependency *dependencies, std::uint32_t dependency_count);
    void destroy();
    void record(VkCommandBuffer cmd, VkFramebuffer framebuffer, VkExtent2D extent, VkDescriptorSet picture) const;

    VkRenderPass pass{};
    hdr::Levels levels;
    int pattern{}; // hdr::Pattern, the menu's test picture

private:
    const Api *api_{};
    VkDevice dev_{};
    VkPipelineLayout layout_{};
    VkShaderModule vs_{}, fs_{};
    VkPipeline pipeline_{};
    bool pq_{};
};

// Set by a host whose display can show pictures at the moment they were meant for: called before each present with how many
// nanoseconds ago that was (a picture due in the middle of a long display list is drawn late). Null: shown as they come.
inline void (*present_late_hook)(std::uint64_t ns) = nullptr;
// Set by a host that knows its display's rate: how long each picture is shown, in nanoseconds (0: not known). Split screen
// then puts its picture together at that pace. Null: each time a player has a new one.
inline std::uint64_t (*display_period_hook)() = nullptr;

class Presenter final : public PictureTarget {
public:
    // Returns nullptr (after logging why) when the context has no surface or no swapchain can be made.
    // `pixel_size` gives the window's drawing area in pixels, for surfaces that leave the swapchain's size to the caller.
    [[nodiscard]] static std::unique_ptr<Presenter> create(Context &context, std::function<void(int &, int &)> pixel_size);
    ~Presenter();
    Presenter(const Presenter &) = delete;
    Presenter &operator=(const Presenter &) = delete;

    [[nodiscard]] VkDescriptorSetLayout set_layout() const override { return pass_.set_layout; }
    [[nodiscard]] VkSampler sampler(bool linear) const override { return pass_.samplers[linear ? 1 : 0]; }
    [[nodiscard]] VkExtent2D extent() const override { return c_.swapchain_extent; }

    // ---- for a renderer with its own command buffers
    // The next swapchain image, signalling `acquired` once it can be drawn into. False when there is none to draw into
    // now (a minimized window, a swapchain being made again): show nothing this time.
    bool acquire(VkSemaphore acquired, std::uint32_t &index) override;
    void record(VkCommandBuffer cmd, std::uint32_t index, const Layer *layers, std::size_t count) override;
    [[nodiscard]] VkSemaphore rendered(std::uint32_t index) const override { return rendered_[index]; }
    // Queues the image for the window. False when the device is lost.
    bool present(std::uint32_t index) override;

    // ---- for a picture in memory: `pixels` holds width x height RGBA8 values (R in the low byte), `stride` per row.
    // Shown at the PSP's 480:272 with nearest filtering, as the host's 2D renderer shows it. False when the device is lost.
    bool show(const std::uint32_t *pixels, int width, int height, int stride);

    // ---- tests and debugging
    // The next picture recorded is also copied out of the swapchain image (where the surface allows it); take_capture
    // then waits for the GPU and hands it over as RGBA8 with the window's size. False when there is none. With HDR it is
    // the picture before its conversion: the same as without.
    void request_capture() { capture_requested_ = true; }
    bool take_capture(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
    [[nodiscard]] VkPresentModeKHR present_mode() const { return c_.present_mode; }

private:
    Presenter(Context &context, std::function<void(int &, int &)> pixel_size)
        : c_(context), api_(context.api), dev_(context.device), pixel_size_(std::move(pixel_size)) {}
    bool init();
    bool recreate_swapchain();
    void destroy_swapchain_resources();
    [[nodiscard]] VkExtent2D window_extent() const;
    bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer &buffer, VkDeviceMemory &memory, void *&mapped);

    Context &c_;
    const Api &api_;
    VkDevice dev_;
    std::function<void(int &, int &)> pixel_size_;

    PicturePass pass_;
    // With HDR the pictures are put together here, and hdr_ draws the result into the window.
    struct Canvas {
        VkImage image{};
        VkDeviceMemory memory{};
        VkImageView view{};
        VkFramebuffer framebuffer{};
    };
    bool make_canvas();
    void destroy_canvas();
    Canvas canvas_;
    HdrPass hdr_;
    VkDescriptorPool canvas_pool_{};
    VkDescriptorSet canvas_set_{};
    std::vector<VkImageView> views_;
    std::vector<VkFramebuffer> framebuffers_;
    std::vector<VkSemaphore> rendered_;
    VkExtent2D last_window_{};
    bool stale_{};
    bool lost_{};

    // show(): its own frames in flight
    struct Frame {
        VkCommandBuffer cmd{};
        VkFence fence{};
        VkSemaphore acquired{};
        bool submitted{};
        VkBuffer staging{};
        VkDeviceMemory staging_memory{};
        void *mapped{};
        VkImage image{};
        VkDeviceMemory image_memory{};
        VkImageView view{};
        VkDescriptorSet set{};
        bool image_ready{};
    };
    bool prepare_frames();
    VkCommandPool pool_{};
    VkDescriptorPool descriptor_pool_{};
    std::array<Frame, 2> frames_{};
    std::size_t frame_{};
    bool frames_ready_{};

    // captures
    bool capture_requested_{}, capture_recorded_{};
    VkBuffer capture_buffer_{};
    VkDeviceMemory capture_memory_{};
    void *capture_mapped_{};
    VkDeviceSize capture_size_{};
    VkExtent2D capture_extent_{};
};

} // namespace mhf::psp::vk
