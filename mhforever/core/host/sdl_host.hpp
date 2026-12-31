#pragma once

// Desktop host built on SDL3: one window that shows the emulated screen, keyboard and gamepad input (any controller
// SDL knows, which includes everything Steam Input exposes), and a stereo audio stream (docs/07-launcher-ux.md).
// The interface and its types are in host/host.hpp.

#include "host/host.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mhf::host {

class SdlHost final : public Host {
public:
    SdlHost();
    ~SdlHost() override;

    bool open(const HostOptions &options) override;
    void set_keymap(const KeyBindings &bindings) override;
    void set_padmap(const PadBindings &bindings) override;
    bool poll() override;
    void present(const std::uint32_t *pixels, int width, int height, int stride) override;
    [[nodiscard]] GamepadState input() const override;
    [[nodiscard]] GamepadState controllers() const override;
    [[nodiscard]] bool controller_connected() const override;
    [[nodiscard]] std::vector<KeyEvent> take_key_events() override;
    [[nodiscard]] std::vector<MouseEvent> take_mouse_events() override;
    void set_mouse_events(bool on) override;
    void set_capture(bool on, bool wheel = false) override;
    [[nodiscard]] bool has_action_inputs() const override { return true; }
    [[nodiscard]] bool holds(const std::string &input) const override;
    [[nodiscard]] std::vector<CapturedInput> take_captured() override;
    // Seats over SDL_JoystickIDs: a controller that comes back gets a new id from SDL, so it plays its seat again only
    // once it is given that seat again (SeatMap).
    [[nodiscard]] int gamepad_count() const override;
    [[nodiscard]] GamepadInfo gamepad(int index) const override;
    [[nodiscard]] GamepadState gamepad_input(std::uint64_t id) const override;
    void set_seat(int seat, std::uint64_t id) override;
    [[nodiscard]] GamepadState seat_input(int seat) const override;
    [[nodiscard]] GamepadState seat_controllers(int seat) const override;
    void set_seat_padmap(int seat, const PadBindings &bindings) override;
    void rumble(int seat, float low, float high, int ms) override;
    void light(int seat, int rgb) override;
    [[nodiscard]] std::vector<CapturedInput> take_seat_captured(int seat) override;
    void set_action_inputs(const std::vector<std::string> &names) override;
    [[nodiscard]] std::vector<int> take_action_inputs() override;
    void claim_action_inputs(std::vector<bool> claimed) override;
    [[nodiscard]] std::string clipboard_text() const override;
    bool set_clipboard_text(const std::string &text) override;
    void show_cursor(bool show) override;
    void set_relative_mouse(bool on) override;
    void mouse_motion(double &x, double &y) const override;
    void script_mouse_motion(double x, double y) override;
    void set_text_input(bool on) override;
    // The SDL_Window (for OpenGL contexts); nullptr before open().
    [[nodiscard]] void *window_handle() const override;
    bool vulkan_window(VulkanWindow &window) const override;
    bool reopen_window(const HostOptions &options) override;
    void toggle_fullscreen() override;
    [[nodiscard]] WindowRect window_rect() const override;
    void window_pixel_size(int &width, int &height) const override;
    void raise() override;
    void queue_audio(const std::int16_t *stereo, std::size_t frames) override;
    [[nodiscard]] std::size_t queued_audio_frames() const override;
    void set_audio_speed(float speed) override;

    struct Impl;

private:
    bool create_window(const HostOptions &options);
    bool create_renderer(unsigned long long window_flags);
    std::unique_ptr<Impl> impl_;
};

} // namespace mhf::host
