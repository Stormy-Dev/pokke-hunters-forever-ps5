#pragma once

// Split screen's picture (issue #216, Vulkan only): the latest picture of each player's renderer (vk::ViewTarget) drawn
// into its part of the window (split_layout.hpp) with a thin border, on a thread of its own. Its target is the window
// (vk::Presenter) or, in tests, a vk::ViewTarget of the window's size.
//
// Each picture: wait for the last one's GPU work and release the pictures it held, acquire the target's image (the only
// wait for the display), latch every view's picture for now, record one quad per view, submit, present. A view holds
// at most one latched picture at a time, which is what lets four slots per view suffice.
//
// The scene (which views, in which order, and the panels) may change while it runs (players joining and leaving): the
// new one is taken at the next picture, after the last one's GPU work is done, so once wait_scene() returns nothing of
// the compositor refers to a view of an earlier scene any more.
//
// Shutting down: the renderers stop publishing (are destroyed), then stop() (joins the thread, waits for its own GPU
// work, holds nothing after), then the ViewTargets go, then the Presenter and the context.

#include "split_layout.hpp"
#include "vk_view.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace mhf::psp::vk {

class Compositor {
public:
    struct Options {
        int border = 2; // pixels around each view when there are several (0: none)
        float border_color[4] = {0.0f, 0.0f, 0.0f, 1.0f}; // black: a gap between the players, not a line
        bool side_by_side = false; // two players: left and right instead of one above the other
    };

    // What is drawn: the players' pictures in the layout of views.size() (split_layout.hpp), and with three players a
    // panel in the fourth quadrant; a hint over the top right corner of the window, drawn 1:1 and blended (premultiplied).
    // The views belong to the caller and must outlive the scene (wait_scene, stop).
    struct Scene {
        std::vector<ViewTarget *> views; // 1..4, in layout order
        ViewTarget *panel = nullptr;
        ViewTarget *hint = nullptr;
    };

    // `target` belongs to the caller and must outlive the compositor. Returns nullptr (after logging why) when it cannot
    // start.
    [[nodiscard]] static std::unique_ptr<Compositor> create(Context &context, PictureTarget &target, Scene scene, Options options);
    // `views`: one per player, 1..4, in player order.
    [[nodiscard]] static std::unique_ptr<Compositor> create(Context &context, PictureTarget &target, std::vector<ViewTarget *> views,
                                                            Options options) {
        return create(context, target, Scene{std::move(views)}, options);
    }
    [[nodiscard]] static std::unique_ptr<Compositor> create(Context &context, PictureTarget &target, std::vector<ViewTarget *> views) {
        return create(context, target, std::move(views), Options{});
    }
    ~Compositor(); // stop()s
    Compositor(const Compositor &) = delete;
    Compositor &operator=(const Compositor &) = delete;

    // Where view `k` is drawn in a target of width x height: the size its ViewTarget is best made at (drawn 1:1).
    [[nodiscard]] static ViewRect view_rect(int views, int k, int width, int height, const Options &options);
    [[nodiscard]] static ViewRect view_rect(int views, int k, int width, int height) {
        return view_rect(views, k, width, height, Options{});
    }

    // Composes on its own thread, each time a view publishes a new picture (and at least every 100 ms); where the display's
    // rate is known (display_period_hook), at most that often and evenly, each time with every view's picture for that moment (picture_slots.hpp).
    void start();
    // Joins the thread and waits for its last picture's GPU work: afterwards it holds no picture of any view.
    void stop();
    // One picture now, on the caller's thread (only while not started). False when there was nothing to draw into or
    // the device is lost.
    bool compose();

    // Any thread: the scene from the next picture on (while not started: at once).
    void set_scene(Scene scene);
    // Waits until the compositor holds and reads nothing of the scenes before the last set_scene() (their views may be
    // destroyed then). False when `timeout` passed first.
    bool wait_scene(std::chrono::milliseconds timeout);

    [[nodiscard]] std::uint64_t pictures() const { return pictures_.load(std::memory_order_relaxed); }
    // The time compose() took (its CPU side, with the waits for the last picture's GPU work and for the target), in
    // microseconds: all of it and the longest. For measuring what the compositor costs.
    [[nodiscard]] double compose_us() const { return compose_us_.load(std::memory_order_relaxed); }
    [[nodiscard]] double longest_compose_us() const { return longest_us_.load(std::memory_order_relaxed); }

private:
    Compositor(Context &context, PictureTarget &target, Scene scene, Options options)
        : c_(context), api_(context.api), dev_(context.device), target_(target), scene_(std::move(scene)), options_(options) {}
    bool init();
    void run();
    void finish_last(); // waits for the last picture's GPU work and releases what it held
    void take_scene();  // the scene set_scene() asked for, after finish_last()
    void listen(const Scene &scene, bool on);
    VkDescriptorSet descriptor(VkImageView view);

    Context &c_;
    const Api &api_;
    VkDevice dev_;
    PictureTarget &target_;
    Scene scene_; // the compositor's thread's (or compose()'s caller's)
    Options options_;

    VkCommandPool pool_{};
    VkCommandBuffer cmd_{};
    VkFence fence_{};
    VkSemaphore acquired_{};
    bool submitted_{};
    struct Held {
        ViewTarget *view;
        int slot;
    };
    std::vector<Held> held_; // what the last picture latched
    VkDescriptorPool descriptor_pool_{}; // the last picture's sets, reset for each picture
    std::atomic<std::uint64_t> pictures_{};
    std::atomic<double> compose_us_{0.0}, longest_us_{0.0};

    // The [pictures] line, every ten seconds where the display's rate is known: for every view the pictures it really
    // showed, and what the longest compose() waited for.
    enum Step { kGpu, kImage, kRecord, kLock, kSubmit, kPresent, kSteps };
    void step(Step s); // the time since the last step was this one's
    void tell_pictures(std::chrono::steady_clock::time_point now);
    void count_anew(std::chrono::steady_clock::time_point now);
    // MHF_PICTURE_ORDER=newest|time|turn: which picture of a view is taken where the display's rate is known; compare: each of
    // them for ten seconds in turn, a [pictures] line for each.
    [[nodiscard]] PictureOrder order_now(std::chrono::steady_clock::time_point now) const;
    PictureOrder order_ = PictureOrder::Newest; // the picture's being made
    std::vector<PictureCount> counts_; // of scene_.views
    std::chrono::steady_clock::time_point told_{}, step_from_{};
    std::uint32_t composed_{}; // since told_
    double told_us_{}, told_longest_us_{};
    std::array<double, kSteps> steps_us_{}, longest_steps_us_{};

    std::chrono::steady_clock::time_point due_{}; // the next picture, at the display's pace
    std::chrono::steady_clock::time_point meant_{}; // when the one being made was due (none: shown as it comes)
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::mutex mutex_;
    std::condition_variable wake_, scene_taken_;
    bool stop_{}, news_{};
    std::optional<Scene> pending_;      // set_scene's, for the next picture
    std::uint64_t asked_{}, taken_{};  // scenes asked for and taken
};

} // namespace mhf::psp::vk
