#pragma once

// The host a game runs in: the screen the emulated picture is shown on, the player's input, the sound output. The
// desktop host is SdlHost (host/sdl_host.hpp); a platform without SDL brings its own and provides make_host(). The
// frontend (platforms/psp/frontend) only talks to this interface. Console-independent: platforms map GamepadState to
// their own buttons.

#include "host/keymap.hpp"
#include "host/padmap.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mhf::host {

struct GamepadState {
    bool south{}, east{}, west{}, north{};      // face buttons (A/B/X/Y on Xbox layout: south = A)
    bool left_shoulder{}, right_shoulder{};
    bool start{}, select{}, guide{};
    bool up{}, down{}, left{}, right{};
    float left_x{}, left_y{};                   // -1..1
    float right_x{}, right_y{};
};

// Keyboard input for text and menus (dialogs drawn by the platform), in the order it happened.
struct KeyEvent {
    enum class Kind { Text, Enter, Escape, Backspace, Left, Right, Up, Down, PrevTab, NextTab, Chat } kind = Kind::Text;
    std::string text; // Kind::Text: UTF-8
    // Kind::Chat: the T key (by its place), while no text is typed and the player bound it to no button (its advanced
    // controls are up to the frontend).
};

// The mouse over the window's drawing area, for menus drawn by the game. Positions are fractions of the window (0..1).
struct MouseEvent {
    enum class Kind { Move, Down, Up, Wheel } kind = Kind::Move;
    float x{}, y{};
    int wheel{}; // Wheel: +1 up, -1 down
    bool touch{}; // from a finger on a touch screen (it taps when lifted and drags to scroll)
};

// A key or controller button pressed while the host is capturing input to rebind it (set_capture): a UI Events code
// ("KeyK", "ArrowLeft") for the keyboard, a gamepad name ("south", "left_trigger") for a controller.
struct CapturedInput {
    bool pad{};
    std::string name;
};

// A controller the host knows (Host::gamepad). `id` stays the same while it is connected and, where the platform can
// tell, when the same controller comes back (SDL: its SDL_JoystickID; PS5: the logged-in user it belongs to). 0 is no
// controller. `name` is the controller's (SDL) or its owner's (PS5: the user's name). `profile` says who plays with it,
// where the platform knows: a key that stays the same for the same person across runs, made of letters, digits and
// '-' ("user-<id>" for a PS5 user, "guest" for a PS5 guest); empty when nobody is known (a desktop's controller). A game
// keeps a player's saves by it.
struct GamepadInfo {
    std::uint64_t id{};
    std::string name;
    bool connected{};
    std::string profile{};
};

// Seats: several players in one process (split screen), each with a controller of their own. Seat 0 is the first player
// and also has the keyboard and the mouse. While no seat has a controller (Host::set_seat), seat 0 reads every
// controller, as a host with one player always has.
inline constexpr int kMaxSeats = 4;

struct HostOptions {
    const char *title = "MH-Forever";
    int width = 480;   // emulated screen size
    int height = 272;
    int scale = 2;     // initial window scale
    float display_share = 0; // above 0, the window never opens larger than this share of the display's free area
    bool hidden = false; // no visible window (tests, servers)
    int audio_rate = 44100;
    bool opengl = false; // window for an OpenGL 3.3 core context (the caller draws); no 2D renderer until needed
    bool vulkan = false; // window for a Vulkan surface (the caller draws, see Host::vulkan_window)
};

// What a Vulkan renderer needs from the window. Vulkan's own types are left out, so the host does not need Vulkan's
// headers and nothing links against a Vulkan library.
struct VulkanWindow {
    void *get_instance_proc_addr = nullptr;       // PFN_vkGetInstanceProcAddr
    std::vector<std::string> instance_extensions; // what the instance needs for create_surface
    // Makes the window's surface: `instance` is a VkInstance, `surface` points to the VkSurfaceKHR to set.
    std::function<bool(void *instance, void *surface)> create_surface;
};

// Advanced controls (host/actions.hpp), the first player's: the inputs bound to actions, which ActionPlayer reads, and what
// ActionMenu (host/action_menu.hpp) needs to bind them.
class ActionInputs {
public:
    virtual ~ActionInputs() = default;
    // The inputs to answer for, by name; an unknown one never counts as held. A controller's are read from seat 0's, or
    // from every controller while no seat has one.
    virtual void set_action_inputs(const std::vector<std::string> &) {}
    // Whether each of them is held, in their order; for the wheel, the steps it turned since the last call.
    [[nodiscard]] virtual std::vector<int> take_action_inputs() { return {}; }
    // Those that belong to an action now, in the same order: the first player's input leaves them out until this changes.
    virtual void claim_action_inputs(std::vector<bool> claimed) { (void)claimed; }
    // Debugging (MHF_INPUT_SCRIPT): says how far the held mouse has moved, instead of the mouse itself.
    virtual void script_mouse_motion(double x, double y) {
        (void)x;
        (void)y;
    }
    // Whether this host reads any of that: without it the menu shows only the simple buttons.
    [[nodiscard]] virtual bool has_action_inputs() const { return false; }

    // Mouse events since the last call, collected by poll() only while set_mouse_events(true) (left button and wheel).
    [[nodiscard]] virtual std::vector<MouseEvent> take_mouse_events() { return {}; }
    // While on, every new key press and controller button press is also reported by take_captured(), by name, whatever the
    // bindings are: the in-game menu uses it to learn the button a player wants to assign. `wheel`: the mouse wheel's
    // steps too ("WheelUp", "WheelDown").
    virtual void set_capture(bool on, bool wheel = false) {
        (void)on;
        (void)wheel;
    }
    [[nodiscard]] virtual std::vector<CapturedInput> take_captured() { return {}; }
    // Whether one input is held now, by its name in actions.hpp ("KeyE", "Mouse1", "pad.south").
    [[nodiscard]] virtual bool holds(const std::string &input) const {
        (void)input;
        return false;
    }
};

class Host : public ActionInputs {
public:
    Host() = default;
    ~Host() override = default;
    Host(const Host &) = delete;
    Host &operator=(const Host &) = delete;

    // Opens the screen and audio. Returns false (and logs why) when the host cannot start.
    virtual bool open(const HostOptions &options) = 0;

    // Which physical key, and which button of a controller, stands for which button of the emulated pad. The defaults are
    // KeyBindings{} and PadBindings{}; the launcher passes the player's choices, see docs/07-launcher-ux.md section 5.
    virtual void set_keymap(const KeyBindings &bindings) = 0;
    virtual void set_padmap(const PadBindings &bindings) = 0;

    // Processes pending events. Returns false once the user asked to close the window.
    virtual bool poll() = 0;

    // Shows one frame. `pixels` holds width*height ABGR8888 values (R in the low byte), `stride` pixels per row.
    virtual void present(const std::uint32_t *pixels, int width, int height, int stride) = 0;

    [[nodiscard]] virtual GamepadState input() const = 0;
    // The controllers alone, by their own buttons: what a menu of ours reads. In input() the keys count too, as the
    // buttons they stand for in the game, and the menu takes the keyboard by itself.
    [[nodiscard]] virtual GamepadState controllers() const { return input(); }
    [[nodiscard]] virtual bool controller_connected() const { return gamepad_count() > 0; }

    // Key events since the last call (collected by poll()).
    [[nodiscard]] virtual std::vector<KeyEvent> take_key_events() { return {}; }
    virtual void set_mouse_events(bool) {}

    // Controllers and seats (kMaxSeats). The names differ from input(), set_padmap() and take_captured() so that a host
    // overriding only those does not hide these. The defaults are a host with one seat: seat 0 is input(), the others
    // are idle, and no controller is listed.
    //
    // The controllers connected now, by index (0..gamepad_count()-1; the order may change when one comes or goes).
    [[nodiscard]] virtual int gamepad_count() const { return 0; }
    [[nodiscard]] virtual GamepadInfo gamepad(int index) const {
        (void)index;
        return {};
    }
    // One controller's state, by GamepadInfo::id, read with the bindings of the seat it has (the default bindings when it
    // has none): how a player who has no seat yet asks for one. Idle for an id that is not connected.
    [[nodiscard]] virtual GamepadState gamepad_input(std::uint64_t id) const {
        (void)id;
        return {};
    }
    // The controller the program was started with (a console's: the user who started the title), by id; 0 when the
    // platform does not tell. Split screen gives it player 1's seat at once.
    [[nodiscard]] virtual std::uint64_t initial_gamepad() const { return 0; }
    // Gives seat `seat` the controller `id` (0: none). A controller that is gone keeps its seat and reads idle; when the
    // same id comes back it plays that seat again.
    virtual void set_seat(int seat, std::uint64_t id) {
        (void)seat;
        (void)id;
    }
    // A seat's input: its controller with its bindings, plus the keyboard and the mouse for seat 0. While no seat has a
    // controller, seat 0 is input() and the others are idle.
    [[nodiscard]] virtual GamepadState seat_input(int seat) const { return seat == 0 ? input() : GamepadState{}; }
    // A seat's controller alone, as controllers().
    [[nodiscard]] virtual GamepadState seat_controllers(int seat) const { return seat == 0 ? controllers() : seat_input(seat); }
    // A seat's controller bindings; set_padmap() is seat 0's.
    virtual void set_seat_padmap(int seat, const PadBindings &bindings) {
        if (seat == 0) set_padmap(bindings);
    }
    // Runs the motors of a seat's controller for `ms` (`low` the heavy one, `high` the light one, 0..1), in place of what
    // it still does. While no seat has a controller, seat 0's goes to those that input() reads.
    virtual void rumble(int seat, float low, float high, int ms) {
        (void)seat;
        (void)low;
        (void)high;
        (void)ms;
    }
    // The colour of the light on a seat's controller, 0xRRGGBB, or -1 for the one the system gives it. Seats as in rumble().
    virtual void light(int seat, int rgb) {
        (void)seat;
        (void)rgb;
    }
    // What take_captured() reports, only from the seat's controller (and the keyboard and mouse for seat 0). While no
    // seat has a controller, seat 0 gets everything, as from take_captured().
    [[nodiscard]] virtual std::vector<CapturedInput> take_seat_captured(int seat) {
        if (seat == 0) return take_captured();
        return {};
    }
    // The system clipboard's text ("" when it holds none), and putting text there.
    [[nodiscard]] virtual std::string clipboard_text() const { return {}; }
    virtual bool set_clipboard_text(const std::string &) { return false; }
    // Shows or hides the mouse cursor over the window.
    virtual void show_cursor(bool) {}
    // Mouse look: while on (and the window has the focus), the mouse is held in the window with its pointer hidden, and
    // its motion adds up into mouse_motion(). The system lets it go when the window loses the focus and takes it again
    // when it comes back.
    virtual void set_relative_mouse(bool) {}
    // The mouse's motion while held, added up since the window opened (pointer units; right and down positive).
    virtual void mouse_motion(double &x, double &y) const {
        x = 0.0;
        y = 0.0;
    }
    // Text entry (IME, typed characters). While it is on, the keyboard no longer acts as a gamepad.
    virtual void set_text_input(bool) {}

    // The native window (an SDL_Window for OpenGL contexts); nullptr before open() and on hosts without one.
    [[nodiscard]] virtual void *window_handle() const { return nullptr; }
    // After open() with HostOptions::vulkan: how a Vulkan renderer reaches the window. False (and logged) when it cannot.
    virtual bool vulkan_window(VulkanWindow &window) const {
        (void)window;
        return false;
    }
    // Makes the window again for other options (a renderer that could not start on it: Vulkan falls back to OpenGL).
    // Returns false (and logs why) when it cannot; the window is then gone.
    virtual bool reopen_window(const HostOptions &options) {
        (void)options;
        return false;
    }
    // Toggles borderless fullscreen.
    virtual void toggle_fullscreen() {}
    // Where the window's drawing area is on the desktop (screen pixels) and whether it is fullscreen.
    struct WindowRect {
        int x{}, y{}, width{}, height{};
        bool fullscreen{};
    };
    [[nodiscard]] virtual WindowRect window_rect() const = 0;
    // The window's drawing area in pixels (more than window_rect() on a high-DPI display).
    virtual void window_pixel_size(int &width, int &height) const = 0;
    // Brings the window to the front and gives it the keyboard focus.
    virtual void raise() {}

    // Queues interleaved stereo 16-bit samples for playback. Drops audio rather than growing the queue unbounded.
    virtual void queue_audio(const std::int16_t *stereo, std::size_t frames) = 0;
    [[nodiscard]] virtual std::size_t queued_audio_frames() const = 0;
    // Plays what is queued a little faster or slower (1 is as it came), so that a queue can be held at a size.
    virtual void set_audio_speed(float) {}
};

// The host of this build: SdlHost on desktops and Android, the platform's own where there is no SDL. Defined by the
// library that provides the host (mhf_core_host, or the one named by MHF_HOST_LIBRARY).
std::unique_ptr<Host> make_host();

} // namespace mhf::host
