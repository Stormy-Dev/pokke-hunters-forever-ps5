#pragma once

// A host for tests: no window, no sound device, controllers that come, go and press buttons as a test says. Seats behave
// as host/host.hpp describes them (SdlHost does the same over SDL's controllers): while no seat has a controller, seat 0
// reads the keyboard and every controller.

#include "host/host.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mhf::test {

class FakeHost final : public host::Host {
public:
    struct Pad {
        host::GamepadInfo info;
        host::GamepadState state;
    };

    // The test's side.
    void plug(std::uint64_t id, std::string name = "Fake pad", std::string profile = {}) {
        pads_.push_back({{id, std::move(name), true, std::move(profile)}, {}});
    }
    // The controller the program was started with (Host::initial_gamepad).
    void set_initial(std::uint64_t id) { initial_ = id; }
    void unplug(std::uint64_t id) {
        pads_.erase(std::remove_if(pads_.begin(), pads_.end(), [id](const Pad &p) { return p.info.id == id; }), pads_.end());
    }
    void press(std::uint64_t id, host::GamepadState state) {
        for (Pad &p : pads_) {
            if (p.info.id == id) p.state = state;
        }
    }
    void press_key(host::GamepadState state) { keys_ = state; }
    // A captured button, from a controller (0: the keyboard).
    void capture(std::uint64_t from, host::CapturedInput input) { captured_.push_back({std::move(input), from}); }
    // Keyboard and mouse events, as the window would have them (the mouse's only while asked for, set_mouse_events).
    void type(host::KeyEvent event) { key_events_.push_back(std::move(event)); }
    void click(host::MouseEvent event) {
        if (mouse_events_) mouse_events_list_.push_back(event);
    }
    void set_window(int width, int height) { width_ = width, height_ = height; }
    // The sound device plays `frames` of what was queued.
    void play(std::size_t frames) { audio_queued_ -= std::min(frames, audio_queued_); }
    std::vector<std::int16_t> audio;   // everything queued, interleaved stereo
    std::string clipboard;
    int fullscreen_toggles = 0;
    std::vector<std::pair<int, int>> rumbles; // (seat, ms) of each rumble()
    std::vector<std::pair<int, int>> lights;  // (seat, rgb) of each light()
    bool mouse_events_on() const { return mouse_events_; }
    bool capturing() const { return capture_; }
    bool text_input = false, relative_mouse = false;
    [[nodiscard]] std::uint64_t seat_pad(int seat) const { return seat_pad_[static_cast<std::size_t>(seat)]; }
    [[nodiscard]] const host::PadBindings &seat_padmap(int seat) const { return padmaps_[static_cast<std::size_t>(seat)]; }

    // The host's side.
    bool open(const host::HostOptions &) override { return true; }
    void set_keymap(const host::KeyBindings &) override {}
    void set_padmap(const host::PadBindings &bindings) override { set_seat_padmap(0, bindings); }
    bool poll() override { return true; }
    void rumble(int seat, float, float, int ms) override { rumbles.emplace_back(seat, ms); }
    void light(int seat, int rgb) override { lights.emplace_back(seat, rgb); }
    void present(const std::uint32_t *, int, int, int) override {}
    [[nodiscard]] host::GamepadState input() const override {
        host::GamepadState s = keys_;
        for (const Pad &p : pads_) merge(s, p.state);
        return s;
    }
    [[nodiscard]] std::vector<host::CapturedInput> take_captured() override {
        std::vector<host::CapturedInput> out;
        for (auto &c : captured_) out.push_back(std::move(c.first));
        captured_.clear();
        return out;
    }
    [[nodiscard]] int gamepad_count() const override { return static_cast<int>(pads_.size()); }
    [[nodiscard]] host::GamepadInfo gamepad(int index) const override {
        return index >= 0 && index < gamepad_count() ? pads_[static_cast<std::size_t>(index)].info : host::GamepadInfo{};
    }
    [[nodiscard]] host::GamepadState gamepad_input(std::uint64_t id) const override {
        const Pad *p = find(id);
        return p != nullptr ? p->state : host::GamepadState{};
    }
    [[nodiscard]] std::uint64_t initial_gamepad() const override { return initial_; }
    void set_seat(int seat, std::uint64_t id) override {
        if (seat >= 0 && seat < host::kMaxSeats) seat_pad_[static_cast<std::size_t>(seat)] = id;
    }
    [[nodiscard]] host::GamepadState seat_input(int seat) const override {
        if (seat < 0 || seat >= host::kMaxSeats) return {};
        if (!any_seat()) return seat == 0 ? input() : host::GamepadState{};
        host::GamepadState s = seat == 0 ? keys_ : host::GamepadState{};
        if (const Pad *p = find(seat_pad_[static_cast<std::size_t>(seat)])) merge(s, p->state);
        return s;
    }
    void set_seat_padmap(int seat, const host::PadBindings &bindings) override {
        if (seat >= 0 && seat < host::kMaxSeats) padmaps_[static_cast<std::size_t>(seat)] = bindings;
    }
    [[nodiscard]] std::vector<host::CapturedInput> take_seat_captured(int seat) override {
        if (!any_seat()) return seat == 0 ? take_captured() : std::vector<host::CapturedInput>{};
        std::vector<host::CapturedInput> out;
        std::vector<std::pair<host::CapturedInput, std::uint64_t>> rest;
        for (auto &c : captured_) {
            const int owner = owner_of(c.second);
            if (owner == seat) out.push_back(std::move(c.first));
            else if (owner >= 0) rest.push_back(std::move(c));
        }
        captured_.swap(rest);
        return out;
    }
    [[nodiscard]] std::vector<host::KeyEvent> take_key_events() override { return std::exchange(key_events_, {}); }
    [[nodiscard]] std::vector<host::MouseEvent> take_mouse_events() override { return std::exchange(mouse_events_list_, {}); }
    void set_mouse_events(bool on) override { mouse_events_ = on; }
    void set_capture(bool on, bool = false) override { capture_ = on; }
    void set_text_input(bool on) override { text_input = on; }
    void set_relative_mouse(bool on) override { relative_mouse = on; }
    [[nodiscard]] std::string clipboard_text() const override { return clipboard; }
    bool set_clipboard_text(const std::string &text) override {
        clipboard = text;
        return true;
    }
    void toggle_fullscreen() override { ++fullscreen_toggles; }
    [[nodiscard]] WindowRect window_rect() const override { return {0, 0, width_, height_, false}; }
    void window_pixel_size(int &width, int &height) const override { width = width_, height = height_; }
    void queue_audio(const std::int16_t *stereo, std::size_t frames) override {
        audio.insert(audio.end(), stereo, stereo + frames * 2);
        audio_queued_ += frames;
    }
    [[nodiscard]] std::size_t queued_audio_frames() const override { return audio_queued_; }

private:
    static void merge(host::GamepadState &s, const host::GamepadState &p) {
        s.south |= p.south, s.east |= p.east, s.west |= p.west, s.north |= p.north;
        s.left_shoulder |= p.left_shoulder, s.right_shoulder |= p.right_shoulder;
        s.start |= p.start, s.select |= p.select, s.guide |= p.guide;
        s.up |= p.up, s.down |= p.down, s.left |= p.left, s.right |= p.right;
        if (p.left_x * p.left_x > s.left_x * s.left_x) s.left_x = p.left_x;
        if (p.left_y * p.left_y > s.left_y * s.left_y) s.left_y = p.left_y;
        if (p.right_x * p.right_x > s.right_x * s.right_x) s.right_x = p.right_x;
        if (p.right_y * p.right_y > s.right_y * s.right_y) s.right_y = p.right_y;
    }
    [[nodiscard]] const Pad *find(std::uint64_t id) const {
        if (id == 0) return nullptr;
        for (const Pad &p : pads_) {
            if (p.info.id == id) return &p;
        }
        return nullptr;
    }
    [[nodiscard]] bool any_seat() const {
        return std::any_of(seat_pad_.begin(), seat_pad_.end(), [](std::uint64_t id) { return id != 0; });
    }
    [[nodiscard]] int owner_of(std::uint64_t from) const {
        if (from == 0) return 0;
        for (int i = 0; i < host::kMaxSeats; ++i) {
            if (seat_pad_[static_cast<std::size_t>(i)] == from) return i;
        }
        return -1;
    }

    std::vector<Pad> pads_;
    host::GamepadState keys_;
    std::array<std::uint64_t, host::kMaxSeats> seat_pad_{};
    std::uint64_t initial_{};
    std::array<host::PadBindings, host::kMaxSeats> padmaps_{};
    std::vector<std::pair<host::CapturedInput, std::uint64_t>> captured_;
    std::vector<host::KeyEvent> key_events_;
    std::vector<host::MouseEvent> mouse_events_list_;
    bool mouse_events_ = false, capture_ = false;
    int width_ = 0, height_ = 0;
    std::size_t audio_queued_ = 0;
};

} // namespace mhf::test
