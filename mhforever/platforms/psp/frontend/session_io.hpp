#pragma once

// What a player's session of the frontend asks of the host: the player's input, the keyboard and mouse events of the
// in-game menu and the system dialogs, where its picture is shown, the software renderer's picture and its sound. With
// one player, DirectIO hands all of it to the host as it is, on the emulation thread. With several players in one window
// (split screen), each session gets a SeatIO (seat_hub.hpp): the shell's main thread polls the host, and a session sees
// its own seat's input, its part of the window and its own sound queue.

#include "host/host.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mhf::psp {

namespace vk {
class Presenter;
} // namespace vk

#if defined(__PROSPERO__)
inline constexpr bool kKeyboard = false; // the PS5's host reads controllers only
#else
inline constexpr bool kKeyboard = true;
#endif

class SessionIO : public host::ActionInputs {
public:
    SessionIO() = default;
    ~SessionIO() override = default;
    SessionIO(const SessionIO &) = delete;
    SessionIO &operator=(const SessionIO &) = delete;

    // Processes pending events (Host::poll). False once the player asked to quit.
    virtual bool poll() = 0;
    // The player's controller (and the keyboard standing in for it), with the bindings below.
    [[nodiscard]] virtual host::GamepadState input() const = 0;
    // The controller alone, for the menu (Host::controllers), and whether the player has one.
    [[nodiscard]] virtual host::GamepadState controllers() const = 0;
    [[nodiscard]] virtual bool controller_connected() const = 0;
    // Whether the player has a keyboard at all: the menu offers its bindings then.
    [[nodiscard]] virtual bool has_keyboard() const = 0;
    virtual void set_keymap(const host::KeyBindings &bindings) = 0;
    virtual void set_padmap(const host::PadBindings &bindings) = 0;
    // The motors of the player's controller (Host::rumble).
    virtual void rumble(float low, float high, int ms) = 0;
    // The colour of its light (Host::light).
    virtual void light(int rgb) = 0;
    // The menu's and the dialogs' events, as Host's functions of the same names.
    [[nodiscard]] virtual std::vector<host::KeyEvent> take_key_events() = 0;
    [[nodiscard]] std::vector<host::MouseEvent> take_mouse_events() override = 0;
    virtual void set_mouse_events(bool on) = 0;
    void set_capture(bool on, bool wheel = false) override = 0;
    [[nodiscard]] std::vector<host::CapturedInput> take_captured() override = 0;
    virtual void set_text_input(bool on) = 0;
    virtual void show_cursor(bool on) = 0;
    // Mouse look (Host::set_relative_mouse, Host::mouse_motion).
    virtual void set_relative_mouse(bool on) = 0;
    virtual void mouse_motion(double &x, double &y) const = 0;
    [[nodiscard]] virtual std::string clipboard_text() const = 0;
    virtual bool set_clipboard_text(const std::string &text) = 0;
    virtual void toggle_fullscreen() = 0;
    // Where the session's picture is shown: the window's drawing area (the session's part of it in split screen), on
    // the desktop and in pixels.
    [[nodiscard]] virtual host::Host::WindowRect view_rect() const = 0;
    virtual void view_pixel_size(int &width, int &height) const = 0;
    // The software renderer's picture (Host::present), when no GPU renderer draws.
    virtual void present(const std::uint32_t *pixels, int width, int height, int stride) = 0;
    // The session's sound (Host::queue_audio, Host::queued_audio_frames).
    virtual void queue_audio(const std::int16_t *stereo, std::size_t frames) = 0;
    [[nodiscard]] virtual std::size_t queued_audio_frames() const = 0;
    // What the shell has to tell this player over the game ("Press Cross or Options to join"); empty: nothing.
    [[nodiscard]] virtual std::string status() const { return {}; }
    // Split screen with players joining and leaving: this player may leave (their in-game menu offers it), and leaves:
    // poll() is false from then on, so their game ends, and the others play on.
    [[nodiscard]] virtual bool can_leave() const { return false; }
    virtual void leave() {}
};

// One player: everything goes to the host. With Vulkan, the software renderer's picture is shown through Vulkan's
// window (set_presenter), as the host has no picture of its own then.
class DirectIO final : public SessionIO {
public:
    explicit DirectIO(host::Host &host) : host_(host) {}
    void set_presenter(vk::Presenter *presenter) { presenter_ = presenter; }

    bool poll() override { return host_.poll(); }
    [[nodiscard]] host::GamepadState input() const override { return host_.input(); }
    [[nodiscard]] host::GamepadState controllers() const override { return host_.controllers(); }
    [[nodiscard]] bool controller_connected() const override { return host_.controller_connected(); }
    [[nodiscard]] bool has_keyboard() const override { return kKeyboard; }
    void set_keymap(const host::KeyBindings &bindings) override { host_.set_keymap(bindings); }
    void set_padmap(const host::PadBindings &bindings) override { host_.set_padmap(bindings); }
    void rumble(float low, float high, int ms) override { host_.rumble(0, low, high, ms); }
    void light(int rgb) override { host_.light(0, rgb); }
    [[nodiscard]] std::vector<host::KeyEvent> take_key_events() override { return host_.take_key_events(); }
    [[nodiscard]] std::vector<host::MouseEvent> take_mouse_events() override { return host_.take_mouse_events(); }
    void set_mouse_events(bool on) override { host_.set_mouse_events(on); }
    void set_capture(bool on, bool wheel = false) override { host_.set_capture(on, wheel); }
    [[nodiscard]] bool has_action_inputs() const override { return host_.has_action_inputs(); }
    [[nodiscard]] bool holds(const std::string &input) const override { return host_.holds(input); }
    [[nodiscard]] std::vector<host::CapturedInput> take_captured() override { return host_.take_captured(); }
    void set_action_inputs(const std::vector<std::string> &names) override { host_.set_action_inputs(names); }
    [[nodiscard]] std::vector<int> take_action_inputs() override { return host_.take_action_inputs(); }
    void claim_action_inputs(std::vector<bool> claimed) override { host_.claim_action_inputs(std::move(claimed)); }
    void set_text_input(bool on) override { host_.set_text_input(on); }
    void show_cursor(bool on) override { host_.show_cursor(on); }
    void set_relative_mouse(bool on) override { host_.set_relative_mouse(on); }
    void mouse_motion(double &x, double &y) const override { host_.mouse_motion(x, y); }
    void script_mouse_motion(double x, double y) override { host_.script_mouse_motion(x, y); }
    [[nodiscard]] std::string clipboard_text() const override { return host_.clipboard_text(); }
    bool set_clipboard_text(const std::string &text) override { return host_.set_clipboard_text(text); }
    void toggle_fullscreen() override { host_.toggle_fullscreen(); }
    [[nodiscard]] host::Host::WindowRect view_rect() const override { return host_.window_rect(); }
    void view_pixel_size(int &width, int &height) const override { host_.window_pixel_size(width, height); }
    void present(const std::uint32_t *pixels, int width, int height, int stride) override;
    void queue_audio(const std::int16_t *stereo, std::size_t frames) override { host_.queue_audio(stereo, frames); }
    [[nodiscard]] std::size_t queued_audio_frames() const override { return host_.queued_audio_frames(); }

private:
    host::Host &host_;
    vk::Presenter *presenter_{};
    bool vk_failed_logged_{};
};

// Split screen: one of several players in one window, its seat's side of the shell's SeatHub (seat_hub.hpp), where the
// declaration and the implementation are.
class SeatIO;

} // namespace mhf::psp
