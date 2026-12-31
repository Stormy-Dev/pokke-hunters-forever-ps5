#pragma once

// Split screen's seats (several players in one window, Vulkan only): the host belongs to the shell's main thread, which polls it
// every few milliseconds; each player's session runs on a thread of its own and reaches the host only through its
// SeatIO. The SeatHub is what lies between them:
//
// - the main thread (step) gives every seat its controller (host::SeatMap, a controller joins with Cross or Options),
//   keeps a snapshot of each seat's input, and hands seat 0 the keyboard's and the mouse's events (the mouse's in the
//   fractions of player 1's part of the window). What a session asks of the host (bindings, capture, text input, the
//   cursor, fullscreen) is kept and done by the main thread at its next step; reading or setting the clipboard waits
//   for it (a few milliseconds).
// - each session writes its sound into a ring of its own; the main thread mixes the rings (host::AudioMixer) into the
//   host's queue, which it keeps at kDeviceCushion frames (never faster than real time). A session counts its ring and the host's queue as what is
//   queued, so its own steering (session.cpp) holds the whole at its cushion as with one player.
// - quit() ends every session: SeatIO::poll() is false from then on, and the session's host hook ends its program
//   (Runtime::exit_program_from_host, on the session's own thread). Sessions are never paused: two of them may wait for
//   each other (ad hoc between the players).
// - run_games() runs the players' games, each on a thread of its own, while the main thread steps: player 1's at once
//   (with the controller the program was started with, Host::initial_gamepad), every other player's once a controller
//   joins their seat. Until then the seat's thread shows what to press (prompt), with the name of the controller (its
//   owner's on a console) that would join it.
// - drop-in (Games::drop_in): a player may leave (leave(), their in-game menu): their game ends, their seat is free
//   again and a controller may join it later, which starts a new game there. Player 1's game ending ends every game.
//   The layout (set_layout) then follows the players who play.
//
// No Vulkan and no window here: tested with a fake host (platforms/psp/tests/test_seat_hub.cpp).

#include "join_invites.hpp"
#include "session_io.hpp"
#include "split_layout.hpp"

#include "host/audio_mixer.hpp"
#include "host/host.hpp"
#include "host/seat_map.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace mhf::psp {

class SeatHub {
public:
    static constexpr std::size_t kRingFrames = 8192;     // per session, ~186 ms at 44.1 kHz
    static constexpr std::size_t kDeviceCushion = 1024;  // frames the main thread keeps queued at the host (~23 ms)
    static constexpr std::size_t kMaxMixFrames = 2048;   // at most this much mixed per step

    // How the window is shared (split_layout.hpp): the layout's options and each player's picture size, in pixels (the
    // size its renderer draws at, what view_pixel_size() gives). `views` pictures are shown, player k's at place[k] of
    // the layout (-1: not shown); empty `place`: every player at their own place.
    struct Layout {
        int border = 2;
        bool side_by_side = false;
        std::vector<ViewRect> pictures; // one per player; width and height used
        int views = 0;                  // 0: the number of players
        std::vector<int> place;
    };

    // `players`: 1..kMaxSeats; player k plays seat k.
    SeatHub(int players, Layout layout);
    ~SeatHub();
    SeatHub(const SeatHub &) = delete;
    SeatHub &operator=(const SeatHub &) = delete;

    [[nodiscard]] int players() const { return players_; }

    // ---- the main thread
    // One step after Host::poll(): seats, input snapshots, the sessions' requests, the sound. Never waits for a session.
    void step(host::Host &host);
    // Every session ends (poll() false); waiting clipboard calls return. For good.
    void quit();
    [[nodiscard]] bool quitting() const { return quit_.load(std::memory_order_acquire); }
    // Where player `k` is in a window of width x height pixels (the compositor's vk::Compositor::view_rect); empty when
    // the layout does not show them.
    [[nodiscard]] ViewRect view_in_window(int k, int width, int height) const;
    // Any thread: the layout from now on (drop-in: players joined or left).
    void set_layout(Layout layout);
    [[nodiscard]] host::SeatMap &seats() { return seat_map_; }
    [[nodiscard]] const host::AudioMixer::Stats &audio_stats() const { return mixer_.stats(); }
    void set_audio_policy(host::AudioMixer::Policy policy) { mixer_.set_policy(policy); }
    // What player `k` is told now (SeatIO::status).
    [[nodiscard]] std::string status(int k) const;

    // ---- the players' games
    // `start` runs player k's game on a thread of its own and returns its exit code; `pad` is the controller that joined
    // the seat (player 1: the host's initial_gamepad(), or none). `waiting` runs on that thread while the seat waits for
    // a controller, each time its prompt changes (prompt()). `poll` runs on the main thread before every step: false
    // once the window was closed. With `at_once` every game starts at once, players without a controller playing idle.
    //
    // Drop-in (`drop_in`): a seat whose game ended is free again (its controller let go: the next one to press Cross
    // takes it) and its thread waits for the next player; `joined` runs on the seat's thread before `start`, `left`
    // after it, once the game is gone. Player 1's game ending ends every game.
    struct Games {
        std::function<int(int player, const host::GamepadInfo &pad)> start;
        std::function<void(int player, const std::string &prompt)> waiting;
        std::function<bool()> poll;
        bool at_once = false;
        bool drop_in = false;
        std::function<void(int player, const host::GamepadInfo &pad)> joined;
        std::function<void(int player)> left;
    };
    // Runs them on this (the main) thread, a step every ~4 ms, until every game that started has ended (the seats still
    // waiting then end too) or the window was closed (every game is ended). Player 1's exit code; a player who never
    // joined counts 0.
    int run_games(host::Host &host, Games games);
    // Drop-in: player k's game ends (SeatIO::poll() false for it), and the seat is free again. Any thread.
    void leave(int k);
    [[nodiscard]] bool leaving(int k) const {
        return k >= 0 && k < host::kMaxSeats && leaving_[static_cast<std::size_t>(k)].load(std::memory_order_acquire);
    }
    [[nodiscard]] bool drop_in() const { return drop_in_; }
    // Who plays and who could (drop-in's panel): each seat's player while a game runs there, and the controllers without
    // a seat that could take one (host::SeatMap::join_seat), by name ("" when the host has none).
    struct Roster {
        struct Player {
            bool playing{};
            std::string name;
            bool disconnected{};
        };
        std::vector<Player> seats;
        std::vector<std::string> waiting;
        std::vector<std::string> invited; // those of them the hint over the game names now (join_invites.hpp)
        bool operator==(const Roster &) const = default;
    };
    [[nodiscard]] Roster roster() const;
    // What a seat still waiting for its player shows ("Alex: press Cross to play"); empty once it has a game.
    [[nodiscard]] std::string prompt(int k) const;
    // On player k's thread: waits up to `timeout` for a controller to join seat k. True once one did (also when it
    // joined before), with that controller in `pad`; false when the time is up or quitting first.
    bool wait_for_join(int k, host::GamepadInfo &pad, std::chrono::milliseconds timeout);
    // Frames of player `k`'s sound its ring had no room for.
    [[nodiscard]] std::uint64_t audio_dropped(int k) { return mixer_.input(k).dropped(); }

private:
    friend class SeatIO;

    struct Seat {
        // Written by the main thread at each step.
        host::GamepadState input;
        host::GamepadState controller; // the controller alone (Host::seat_controllers)
        bool connected{};              // and whether there is one
        std::vector<host::KeyEvent> keys;     // seat 0
        std::vector<host::MouseEvent> mice;   // seat 0, in fractions of its part of the window
        std::vector<host::CapturedInput> captured;
        double mouse_x{}, mouse_y{};          // seat 0
        host::Host::WindowRect view;          // its part of the window, on the desktop
        std::string status;
        // The seat's game may start (run_games: once a controller joined it), with that controller; else what it shows.
        bool joined{true};
        host::GamepadInfo pad;
        std::string prompt;
        // What the session asked for, done by the main thread at its next step.
        std::optional<host::PadBindings> padmap;
        struct Rumble {
            float low{}, high{};
            int ms{};
        };
        std::optional<Rumble> rumble;
        int light = -1, light_shown = -1; // Host::light: wanted, and what the controller `light_pad` was told
        std::uint64_t light_pad = 0;
        std::optional<host::KeyBindings> keymap;
        // Seat 0's advanced controls (host/actions.hpp): the names asked for, what of them is held (the wheel's steps
        // added up until taken), and what belongs to an action.
        std::optional<std::vector<std::string>> action_names;
        std::vector<int> action_held;
        std::vector<bool> action_wheel, action_down;
        std::optional<std::vector<bool>> action_claims;
        mutable std::map<std::string, bool> watched; // the inputs asked about (holds) while binding one, and whether they are held
        bool capture_wheel{};
        bool mouse_events{}, capture{}, text_input{}, cursor{true}, relative_mouse{};
        int fullscreen_toggles{};
        bool disconnected{}; // its controller is gone (the main thread's SeatMap, for roster())
        bool release{};      // drop-in: its game ended, the main thread frees it at its next step
        // Since when its player's profile is missing from the host's list (signed out), for players 2 to 4.
        std::chrono::steady_clock::time_point absent_since{};
    };
    // What the main thread last told the host for seat 0's wishes (applied only when they change).
    struct Applied {
        bool mouse_events{}, capture{}, text_input{}, cursor{true}, relative_mouse{};
    };
    // A call on the main thread (the clipboard): `done` once it ran.
    struct Job {
        std::function<void(host::Host &)> task;
        bool done{};
    };
    // Runs `task` on the main thread at its next step and waits for it. False (not run) once quitting.
    bool on_main_thread(std::function<void(host::Host &)> task);
    // Seat 0's advanced controls (mutex_ held). True when one of their inputs went down in this step.
    bool step_actions(host::Host &host);
    [[nodiscard]] ViewRect place_in_window(int k, int width, int height) const; // view_in_window with mutex_ held

    int players_;
    Layout layout_;
    host::SeatMap seat_map_;
    mutable std::mutex mutex_; // seats_, jobs_
    std::condition_variable jobs_done_;
    std::condition_variable joined_; // a seat joined, or quitting
    std::vector<Seat> seats_;
    std::vector<std::shared_ptr<Job>> jobs_;
    Applied applied_;
    bool any_capture_{}, capture_wheel_{};
    bool has_actions_{}; // Host::has_action_inputs (mutex_)
    host::AudioMixer mixer_;
    std::vector<std::int16_t> mix_buffer_;
    double audio_owed_ = static_cast<double>(kDeviceCushion); // frames the device may be given (real time since)
    std::chrono::steady_clock::time_point audio_last_{};
    std::atomic<std::size_t> device_queued_{0};
    std::atomic<bool> quit_{false};
    std::atomic<int> games_due_{0}; // run_games: the games that joined and have not ended yet
    std::array<std::atomic<bool>, host::kMaxSeats> leaving_{};
    bool drop_in_{}; // run_games', set before its threads start
    std::vector<std::string> waiting_; // roster(): the controllers without a seat
    std::vector<std::string> invited_; // and those the hint names
    JoinInvites invites_;              // the main thread's
};

// A player's SessionIO in split screen: its seat of the SeatHub. Everything is called on the session's thread.
class SeatIO final : public SessionIO {
public:
    SeatIO(SeatHub &hub, int seat) : hub_(hub), seat_(seat) {}

    bool poll() override { return !hub_.quitting() && !hub_.leaving(seat_); }
    [[nodiscard]] bool can_leave() const override { return hub_.drop_in() && seat_ > 0; }
    void leave() override { hub_.leave(seat_); }
    [[nodiscard]] host::GamepadState input() const override;
    [[nodiscard]] host::GamepadState controllers() const override;
    [[nodiscard]] bool controller_connected() const override;
    [[nodiscard]] bool has_keyboard() const override { return kKeyboard && seat_ == 0; } // the keyboard is player 1's
    void set_keymap(const host::KeyBindings &bindings) override;
    void set_padmap(const host::PadBindings &bindings) override;
    void rumble(float low, float high, int ms) override;
    void light(int rgb) override;
    [[nodiscard]] std::vector<host::KeyEvent> take_key_events() override;
    [[nodiscard]] std::vector<host::MouseEvent> take_mouse_events() override;
    void set_mouse_events(bool on) override;
    void set_capture(bool on, bool wheel = false) override;
    [[nodiscard]] bool has_action_inputs() const override;
    [[nodiscard]] bool holds(const std::string &input) const override;
    [[nodiscard]] std::vector<host::CapturedInput> take_captured() override;
    void set_action_inputs(const std::vector<std::string> &names) override;
    [[nodiscard]] std::vector<int> take_action_inputs() override;
    void claim_action_inputs(std::vector<bool> claimed) override;
    void set_text_input(bool on) override;
    void show_cursor(bool on) override;
    void set_relative_mouse(bool on) override;
    void mouse_motion(double &x, double &y) const override;
    [[nodiscard]] std::string clipboard_text() const override;
    bool set_clipboard_text(const std::string &text) override;
    void toggle_fullscreen() override;
    [[nodiscard]] host::Host::WindowRect view_rect() const override;
    void view_pixel_size(int &width, int &height) const override;
    // Split screen shows only the Vulkan renderer's pictures: the software renderer's is dropped (logged once).
    void present(const std::uint32_t *pixels, int width, int height, int stride) override;
    void queue_audio(const std::int16_t *stereo, std::size_t frames) override;
    [[nodiscard]] std::size_t queued_audio_frames() const override;
    [[nodiscard]] std::string status() const override;

private:
    SeatHub &hub_;
    int seat_;
    bool present_logged_{};
};

} // namespace mhf::psp
