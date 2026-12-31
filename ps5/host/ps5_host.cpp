// SPDX-License-Identifier: GPL-3.0-or-later
// MHForever's host on the PS5 (core/host/host.hpp): the picture on the TV through VkPresenter (RADV, VK_KHR_display on
// VideoOut), the DualSense through scePad, the sound through AudioOut, all via the title shell (shell/pad.c). Messages
// go to stderr, which the title routes into its log.
#include "audio_queue.hpp"
#include "frame_pump.hpp"
#include "pad_map.hpp"
#include "pad_seats.hpp"
#include "vk_display_surface.hpp"
#include "vk_presenter.hpp"

#include "host/host.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
struct ps5_pad_state {
    std::uint32_t buttons;
    std::uint8_t left_x, left_y, right_x, right_y;
    std::uint8_t left_trigger, right_trigger;
    std::uint8_t touch_count;
    std::uint8_t touch_id;
    std::uint16_t touch_x, touch_y;
    std::int32_t connected;
};
int ps5_pad_init(std::int32_t *detail);
int ps5_pad_users(std::int32_t users[4]);
void ps5_pad_user_name(std::int32_t user, char *name, std::size_t size);
std::int32_t ps5_pad_initial_user(void);
std::int32_t ps5_pad_open_user(std::int32_t user);
int ps5_pad_read_handle(std::int32_t handle, ps5_pad_state *out);
void ps5_pad_close_handle(std::int32_t handle);
std::int32_t ps5_pad_rumble_handle(std::int32_t handle, std::uint8_t large, std::uint8_t small);
std::int32_t ps5_pad_light_handle(std::int32_t handle, std::int32_t rgb);
std::int32_t ps5_audio_open(std::uint32_t frames, std::int32_t *detail);
std::int32_t ps5_audio_output(std::int32_t port, const std::int16_t *frames);
std::int32_t ps5_audio_close(std::int32_t port);
// RADV, linked in statically: its loader entry point answers every Vulkan command.
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char *name);
}

namespace mhf::ps5 {

namespace {

constexpr int kOutRate = 48000;
constexpr std::uint32_t kGrain = 256; // frames per AudioOut output (5.3 ms)

void log_line(const std::string &line) { std::fprintf(stderr, "%s\n", line.c_str()); }

// The console's controllers for PadSeats (shell/pad.c).
class ConsolePads final : public PadDevice {
public:
    bool users(std::array<std::int32_t, 4> &out) override { return ps5_pad_users(out.data()) >= 0; }
    std::string name(std::int32_t user) override {
        char buf[32];
        ps5_pad_user_name(user, buf, sizeof buf);
        return buf;
    }
    std::int32_t open(std::int32_t user) override { return ps5_pad_open_user(user); }
    int read(std::int32_t handle, PadSample &sample) override {
        ps5_pad_state s{};
        const int r = ps5_pad_read_handle(handle, &s);
        if (r != 1) return r;
        sample.buttons = s.buttons;
        sample.left_x = s.left_x;
        sample.left_y = s.left_y;
        sample.right_x = s.right_x;
        sample.right_y = s.right_y;
        sample.left_trigger = s.left_trigger;
        sample.right_trigger = s.right_trigger;
        sample.touch_count = s.touch_count;
        sample.touch_x = s.touch_x;
        sample.connected = s.connected != 0;
        return 1;
    }
    void close(std::int32_t handle) override { ps5_pad_close_handle(handle); }
    void motors(std::int32_t handle, std::uint8_t heavy, std::uint8_t light) override {
        const std::int32_t r = ps5_pad_rumble_handle(handle, heavy, light);
        if (r != 0 && !motors_refused_) std::fprintf(stderr, "[ps5host] vibration refused: 0x%08x\n", static_cast<unsigned>(r));
        motors_refused_ = r != 0;
    }
    void light(std::int32_t handle, int rgb) override {
        const std::int32_t r = ps5_pad_light_handle(handle, rgb);
        if (r != 0 && !light_refused_) std::fprintf(stderr, "[ps5host] light refused: 0x%08x\n", static_cast<unsigned>(r));
        light_refused_ = r != 0;
    }

private:
    bool motors_refused_ = false, light_refused_ = false; // logged once
};

class Ps5Host final : public host::Host {
public:
    ~Ps5Host() override {
        if (pump_) {
            const auto st = pump_->stats();
            pump_.reset(); // the display thread ends before the presenter goes
            std::fprintf(stderr, "[ps5host] pictures: %llu submitted, %llu shown, %llu skipped\n",
                         static_cast<unsigned long long>(st.submitted), static_cast<unsigned long long>(st.shown),
                         static_cast<unsigned long long>(st.skipped));
        }
        running_ = false;
        if (audio_thread_.joinable()) audio_thread_.join();
        if (port_ >= 0) ps5_audio_close(port_);
        if (queue_) {
            const auto st = queue_->stats();
            std::fprintf(stderr, "[ps5host] audio: %llu frames played, %llu starved, %llu dropped\n",
                         static_cast<unsigned long long>(st.pulled), static_cast<unsigned long long>(st.starved),
                         static_cast<unsigned long long>(st.dropped));
        }
    }

    bool open(const host::HostOptions &options) override {
        options_ = options;
        // With MHForever's Vulkan renderer the display is its swapchain (vulkan_window); VideoOut opens once per
        // process, so the software renderer's presenter is not opened then.
        if (options.vulkan) {
            open_input_and_audio();
            return true;
        }
        VkPresenter::Options vo;
        vo.display = true;
        vo.target_w = 1920;
        vo.target_h = 1080;
        vo.app_name = options.title;
        const auto t0 = std::chrono::steady_clock::now();
        if (!presenter_.open(vk_icdGetInstanceProcAddr, vo, log_line)) {
            std::fprintf(stderr, "[ps5host] no display\n");
            return false;
        }
        std::fprintf(stderr, "[ps5host] display %dx%d @ %u mHz in %lld ms\n", presenter_.target_width(),
                     presenter_.target_height(), presenter_.refresh_millihertz(),
                     static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));

        // The display waits for its refresh (FIFO); the emulation must not: pictures go to a thread of their own.
        pump_ = std::make_unique<FramePump>([this](const std::uint32_t *pixels, int w, int h) { return show(pixels, w, h); });
        display_w_ = presenter_.target_width();
        display_h_ = presenter_.target_height();
        open_input_and_audio();
        return true; // the PS button suspends the title; closing is the system's
    }

    bool vulkan_window(host::VulkanWindow &window) const override {
        if (!options_.vulkan) return false;
        window.get_instance_proc_addr = reinterpret_cast<void *>(vk_icdGetInstanceProcAddr);
        window.instance_extensions = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_DISPLAY_EXTENSION_NAME};
        window.create_surface = [this](void *instance, void *surface) {
            // The renderer makes in-between pictures up to 120 fps, so the fastest refresh is wanted. The title declares
            // high-frame-rate output (param.json attribute3), so VideoOut runs at 119.88 Hz where the display takes it,
            // whichever mode is picked (PS5 Mesa's wsi_common_videoout.c), else at 59.94 Hz.
            constexpr std::uint32_t want_mhz = 119880;
            DisplaySurface d;
            if (!create_display_surface(vk_icdGetInstanceProcAddr, static_cast<VkInstance>(instance), 3840, 2160, want_mhz, d)) {
                return false;
            }
            *static_cast<VkSurfaceKHR *>(surface) = d.surface;
            display_w_ = static_cast<int>(d.width);
            display_h_ = static_cast<int>(d.height);
            return true;
        };
        return true;
    }

    void open_input_and_audio() {
        {
            std::lock_guard lock(mutex_);
            ensure_pads();
        }
        std::int32_t detail = 0;

        queue_ = std::make_unique<AudioQueue>(options_.audio_rate, kOutRate, static_cast<std::size_t>(options_.audio_rate) / 2);
        port_ = ps5_audio_open(kGrain, &detail);
        std::fprintf(stderr, "[ps5host] audio port %d (%d), %d Hz in, %d Hz out\n", port_, detail, options_.audio_rate, kOutRate);
        if (port_ >= 0) {
            running_ = true;
            audio_thread_ = std::thread([this] { audio_loop(); });
        }
    }

    void set_keymap(const host::KeyBindings &) override {}
    void set_padmap(const host::PadBindings &bindings) override {
        std::lock_guard lock(mutex_);
        bindings_[0] = bindings;
    }

    bool poll() override {
        if (!pads_) return true;
        std::lock_guard lock(mutex_);
        pads_->poll(std::chrono::steady_clock::now());
        // Rebinding (set_capture): the buttons each controller pressed since the last poll. The previous samples are
        // kept also while not capturing, so the Cross that picked the row (still held) is not taken as the new button.
        for (int i = 0; i < pads_->count(); ++i) {
            const std::uint64_t id = pads_->info(i).id;
            if (id == 0) continue;
            const PadSample now = pads_->sample(id);
            if (capture_) {
                for (std::string_view name : newly_pressed(last_samples_[id], now))
                    captured_.push_back({host::CapturedInput{true, std::string(name)}, id});
            }
            last_samples_[id] = now;
        }
        // The touchpad stands in for Select and the menu (pad_map.hpp): its clicks are logged with where they were.
        const PadSample s = pads_->initial();
        const bool click = (s.buttons & pad_bits::kTouchpad) != 0;
        if (click != touch_click_) {
            std::fprintf(stderr, "[ps5host] touchpad %s: %u finger(s), x %u\n", click ? "down" : "up",
                         static_cast<unsigned>(s.touch_count), static_cast<unsigned>(s.touch_x));
            touch_click_ = click;
        }
        return true; // the PS button suspends the title; closing is the system's
    }

    void set_capture(bool on, bool /*wheel*/ = false) override {
        std::lock_guard lock(mutex_);
        capture_ = on;
        captured_.clear();
    }
    std::vector<host::CapturedInput> take_captured() override {
        std::lock_guard lock(mutex_);
        std::vector<host::CapturedInput> out;
        for (auto &c : captured_) out.push_back(std::move(c.first));
        captured_.clear();
        return out;
    }
    // A seat's own controller only; while no seat has one, seat 0 gets everything (host.hpp).
    std::vector<host::CapturedInput> take_seat_captured(int seat) override {
        if (seat < 0 || seat >= host::kMaxSeats) return {};
        bool any = false;
        {
            std::lock_guard lock(mutex_);
            for (const std::uint64_t id : seats_) any = any || id != 0;
        }
        if (!any) return seat == 0 ? take_captured() : std::vector<host::CapturedInput>{};
        std::lock_guard lock(mutex_);
        std::vector<host::CapturedInput> out;
        std::vector<std::pair<host::CapturedInput, std::uint64_t>> rest;
        for (auto &c : captured_) {
            if (c.second == seats_[static_cast<std::size_t>(seat)]) out.push_back(std::move(c.first));
            else rest.push_back(std::move(c));
        }
        captured_.swap(rest);
        return out;
    }

    void present(const std::uint32_t *pixels, int width, int height, int stride) override {
        if (pump_) pump_->submit(pixels, width, height, stride);
    }

    [[nodiscard]] host::GamepadState input() const override {
        std::lock_guard lock(mutex_);
        return pads_ ? map_pad(pads_->initial(), bindings_[0]) : host::GamepadState{};
    }

    // Seats (split screen): a controller is a logged-in user's (pad_seats.hpp). While no seat has one, seat 0 is the
    // initial user's controller, as with one player.
    [[nodiscard]] std::uint64_t initial_gamepad() const override {
        std::lock_guard lock(mutex_);
        ensure_pads();
        return pads_ ? pads_->initial_id() : 0;
    }
    [[nodiscard]] int gamepad_count() const override {
        std::lock_guard lock(mutex_);
        ensure_pads();
        return pads_ ? pads_->count() : 0;
    }
    [[nodiscard]] host::GamepadInfo gamepad(int index) const override {
        std::lock_guard lock(mutex_);
        ensure_pads();
        return pads_ ? pads_->info(index) : host::GamepadInfo{};
    }
    [[nodiscard]] host::GamepadState gamepad_input(std::uint64_t id) const override {
        std::lock_guard lock(mutex_);
        if (!pads_) return {};
        int seat = 0;
        for (int k = 0; k < host::kMaxSeats; ++k)
            if (seats_[k] == id) seat = k;
        return map_pad(pads_->sample(id), bindings_[seat]);
    }
    void set_seat(int seat, std::uint64_t id) override {
        if (seat < 0 || seat >= host::kMaxSeats) return;
        std::lock_guard lock(mutex_);
        if (pads_ && seats_[seat] != id) pads_->light(seats_[seat], -1); // who leaves the seat takes their own light along
        seats_[seat] = id;
    }
    [[nodiscard]] host::GamepadState seat_input(int seat) const override {
        if (seat < 0 || seat >= host::kMaxSeats) return {};
        std::lock_guard lock(mutex_);
        if (!pads_) return {};
        bool any = false;
        for (std::uint64_t id : seats_) any |= id != 0;
        if (!any) return seat == 0 ? map_pad(pads_->initial(), bindings_[0]) : host::GamepadState{};
        return seats_[seat] != 0 ? map_pad(pads_->sample(seats_[seat]), bindings_[seat]) : host::GamepadState{};
    }
    void set_seat_padmap(int seat, const host::PadBindings &bindings) override {
        if (seat < 0 || seat >= host::kMaxSeats) return;
        std::lock_guard lock(mutex_);
        bindings_[seat] = bindings;
    }

    void rumble(int seat, float low, float high, int ms) override {
        if (seat < 0 || seat >= host::kMaxSeats) return;
        std::lock_guard lock(mutex_);
        if (!pads_) return;
        bool any = false;
        for (std::uint64_t id : seats_) any |= id != 0;
        const std::uint64_t id = any ? seats_[seat] : seat == 0 ? pads_->initial_id() : 0;
        if (id != 0) pads_->rumble(id, low, high, ms, std::chrono::steady_clock::now());
    }

    void light(int seat, int rgb) override {
        if (seat < 0 || seat >= host::kMaxSeats) return;
        std::lock_guard lock(mutex_);
        if (!pads_) return;
        bool any = false;
        for (std::uint64_t id : seats_) any |= id != 0;
        const std::uint64_t id = any ? seats_[seat] : seat == 0 ? pads_->initial_id() : 0;
        if (id != 0) pads_->light(id, rgb);
    }

    [[nodiscard]] WindowRect window_rect() const override {
        return {0, 0, display_w_, display_h_, true};
    }
    void window_pixel_size(int &width, int &height) const override {
        width = display_w_;
        height = display_h_;
    }

    void queue_audio(const std::int16_t *stereo, std::size_t frames) override {
        if (!queue_) return;
        // As the SDL host: at most ~200 ms queued, more would only add lag.
        if (queue_->queued() > static_cast<std::size_t>(options_.audio_rate / 5)) return;
        queue_->push(stereo, frames);
    }
    [[nodiscard]] std::size_t queued_audio_frames() const override { return queue_ ? queue_->queued() : 0; }
    void set_audio_speed(float speed) override {
        if (queue_) queue_->set_speed(speed);
    }

private:
    // On the display thread: one picture, and every 5 s how the display keeps up.
    bool show(const std::uint32_t *pixels, int w, int h) {
        const auto t0 = std::chrono::steady_clock::now();
        if (!presenter_.present(pixels, w, h, w)) {
            std::fprintf(stderr, "[ps5host] presenting stopped\n");
            return false;
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++window_shown_;
        window_ms_ += ms;
        window_max_ = std::max(window_max_, ms);
        if (t0 - window_start_ >= std::chrono::seconds(5)) {
            if (window_start_ != std::chrono::steady_clock::time_point{}) {
                const auto st = pump_->stats();
                const double secs = std::chrono::duration<double>(t0 - window_start_).count();
                std::fprintf(stderr, "[ps5host] display %.2f pictures/s, present avg %.2f ms max %.2f ms, skipped so far %llu\n",
                             window_shown_ / secs, window_ms_ / window_shown_, window_max_,
                             static_cast<unsigned long long>(st.skipped));
            }
            window_start_ = t0;
            window_shown_ = 0;
            window_ms_ = window_max_ = 0;
        }
        return true;
    }

    // The controllers, opened at the first call that needs them: the game asks who plays (initial_gamepad, gamepad)
    // before it opens the host. Under mutex_.
    void ensure_pads() const {
        if (pads_tried_) return;
        pads_tried_ = true;
        std::int32_t detail = 0;
        const int pad = ps5_pad_init(&detail);
        std::fprintf(stderr, "[ps5host] pad init %d (%d)\n", pad, detail);
        pad_ready_ = pad == 0;
        if (!pad_ready_) return;
        // Every logged-in user's controller (split screen), the initial user's being the one-player pad.
        pads_ = std::make_unique<PadSeats>(console_pads_, ps5_pad_initial_user());
        pads_->poll(std::chrono::steady_clock::now());
    }

    void audio_loop() {
        std::vector<std::int16_t> grain(kGrain * 2);
        // Gaps once the sound has begun (crackles; the silence before the game's first sound does not count): logged
        // at most once a second, with how many frames were missing.
        std::uint64_t gap_frames = 0;
        auto gap_since = std::chrono::steady_clock::now();
        while (running_) {
            const AudioQueue::Stats before = queue_->stats();
            queue_->pull(grain.data(), kGrain);
            const AudioQueue::Stats after = queue_->stats();
            if (before.pulled != 0) gap_frames += after.starved - before.starved;
            const auto now = std::chrono::steady_clock::now();
            if (gap_frames != 0 && now - gap_since >= std::chrono::seconds(1)) {
                std::fprintf(stderr, "[ps5host] audio gap: %llu frames missing in the last %.1f s\n",
                             static_cast<unsigned long long>(gap_frames),
                             std::chrono::duration<double>(now - gap_since).count());
                gap_frames = 0;
                gap_since = now;
            } else if (gap_frames == 0) {
                gap_since = now;
            }
            if (ps5_audio_output(port_, grain.data()) < 0) {
                std::fprintf(stderr, "[ps5host] AudioOut refused a grain; sound stops\n");
                return;
            }
        }
    }

    host::HostOptions options_;
    VkPresenter presenter_;
    // The display mode: what the surface made in vulkan_window() got (so set there too, through a const call).
    mutable int display_w_{1920}, display_h_{1080};
    std::unique_ptr<FramePump> pump_;
    std::chrono::steady_clock::time_point window_start_{};
    long window_shown_ = 0;
    double window_ms_ = 0, window_max_ = 0;
    mutable std::mutex mutex_;
    mutable ConsolePads console_pads_;
    mutable std::unique_ptr<PadSeats> pads_;
    mutable bool pads_tried_ = false;
    std::array<host::PadBindings, host::kMaxSeats> bindings_{};
    std::array<std::uint64_t, host::kMaxSeats> seats_{};
    bool capture_ = false;
    std::vector<std::pair<host::CapturedInput, std::uint64_t>> captured_; // what was pressed, by which controller
    std::map<std::uint64_t, PadSample> last_samples_;                      // by controller id, for newly_pressed
    mutable bool pad_ready_ = false;
    bool touch_click_ = false;
    std::unique_ptr<AudioQueue> queue_;
    std::int32_t port_ = -1;
    std::atomic<bool> running_{false};
    std::thread audio_thread_;
};

} // namespace

} // namespace mhf::ps5

namespace mhf::host {
std::unique_ptr<Host> make_host() { return std::make_unique<ps5::Ps5Host>(); }
} // namespace mhf::host
