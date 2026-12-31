#pragma once

// What the players' sessions (session.hpp) share: the host (the window, the input devices, the sound output) and
// Vulkan's device and window. One player: one session, which reaches the host directly (DirectIO), on the thread that
// runs its game. Split screen (open_split, Vulkan only): 2..4 sessions, each through its seat of a SeatHub
// (seat_hub.hpp), each game on a thread of its own, its renderer drawing into a picture of its own (vk::ViewTarget) that
// the compositor (vk_compositor.hpp) puts into its part of the window; the main thread runs the host (run).
//
// Threads in split screen: the main thread (run: Host::poll and SeatHub::step every ~4 ms), one per player's game (its
// runtime's scheduler, which also runs the session's host hook), each game's GE thread (its renderer) and the
// session's dialog worker, and the compositor's. Shutting down (run, then the destructor): every game ends (SeatHub::quit
// makes SeatIO::poll false, the session's hook calls exit_program_from_host on its own thread) and its runtime, with
// its renderer, is gone when its main returns; the game threads are joined; the compositor stops; then the sessions,
// the ViewTargets, the Presenter, the Vulkan context and the host.

#include "session.hpp"
#include "seat_hub.hpp"
#include "session_io.hpp"
#include "texture_filter.hpp"

#include "host/host.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mhf::psp {

class Shell {
public:
    Shell(); // the host, and the first player's session, which reaches it directly
    ~Shell();
    Shell(const Shell &) = delete;
    Shell &operator=(const Shell &) = delete;

    [[nodiscard]] host::Host &host() { return *host_; }

    // Frontend::set_renderer and Frontend::open, for every session.
    bool set_renderer(const std::string &name);
    void set_hdr(bool on) { hdr_ = on; } // Frontend::set_hdr
    bool open(const char *title, bool hidden, int scale, bool gpu, int render_scale, bool fullscreen,
              TextureFilter texture_filter, int target_fps);

    [[nodiscard]] std::size_t session_count() const { return sessions_.size(); }
    [[nodiscard]] Session &session(std::size_t index = 0) { return *sessions_[index]; }
    // Another player's session, which reaches the host through `io` (a test's own). Before open().
    Session &add_session(std::unique_ptr<SessionIO> io);

    // Split screen: opens the window with Vulkan's renderer (set_renderer("vulkan") first) for `players` (2..4)
    // sessions, each with its seat (player k plays seat k) and its part of the window, and replaces the first player's
    // session (so before any of the sessions is set up). False (logged) without Vulkan or with players out of range:
    // the caller may then play alone (open). The renderers draw at the internal resolution their part of the window
    // needs, `render_scale` at most.
    // With `drop_in`, `players` is the most there may be: player 1 plays alone in the whole window at first, and the
    // layout grows and shrinks as players join and leave (SeatHub::Games::drop_in).
    bool open_split(int players, const char *title, bool hidden, int scale, int render_scale, bool fullscreen,
                    TextureFilter texture_filter, int target_fps, bool drop_in = false);
    [[nodiscard]] bool split() const { return split_ != nullptr; }

    // Runs the players' games: `mains[k]` is player k's (it makes its runtime, attaches session k to it and runs it;
    // the runtime must be gone when it returns). One player (not split): mains[0] on this thread, nothing else. Split
    // screen: each on a thread of its own while this thread runs the host, until every game ended or the window was
    // closed (then every game is ended). Returns the first player's result.
    int run(std::vector<std::function<int()>> mains);
    // The same with players joining (Frontend::run_players): player 1's game at once, every other player's once a
    // controller joins their seat (SeatHub::run_games), their part of the window saying what to press until then.
    // `at_once` (measuring, tests): every player's game starts at once, those without a controller playing idle.
    int run(std::function<int(int player, const host::GamepadInfo &pad)> start, bool at_once = false);
    // On player k's thread before its game is attached (Frontend::choose): a list in its part of the window, picked with
    // its controller. The index, or -1 (not split screen, nothing to pick, quitting).
    int choose(int k, const std::string &title, const std::vector<std::string> &options);

    // ---- split screen, tests and debugging
    [[nodiscard]] SeatHub *seat_hub();
    // Pictures composed so far; player k's last picture (RGBA8, vk::ViewTarget::read). After run().
    [[nodiscard]] std::uint64_t composed_pictures() const;
    bool read_player_picture(int k, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
    // The players the layout shows now, in its order (drop-in: those who play), and the hint shown (drop-in: who could
    // join while one or two play; empty: none).
    [[nodiscard]] std::vector<int> shown_players() const;
    [[nodiscard]] std::string join_hint() const;
    // What the compositor cost so far: pictures and the time they took, in microseconds (all of them, the longest).
    struct ComposeCost {
        std::uint64_t pictures{};
        double total_us{}, longest_us{};
    };
    [[nodiscard]] ComposeCost compose_cost() const;

private:
    struct Vulkan; // Vulkan's device and window, in a build with the Vulkan renderer
    struct Split;  // split screen's seats, pictures and compositor
    bool start_vulkan(bool split);
    int run_split(SeatHub::Games games);
    // Player k's part of the window while no game draws there: `view` drawn as the in-game dialogs are, over black.
    void show_panel(int k, const DialogView &view);
    void configure_sessions(bool open, bool gpu, int render_scale, TextureFilter texture_filter, int target_fps,
                            const char *title);
    // ---- drop-in (Vulkan only), split_->mutex held where it says locked
    void relayout(int player, bool in);
    void relayout_locked(const std::vector<int> &shown);
    void reap_locked(std::chrono::milliseconds wait);
    void update_panels_locked();
    void panels();                // the thread that draws the status panel and the hint
    void renew_session(int k);   // a fresh session for the seat's next player, set up as the last one was

    // Destroyed from the last: the sessions first (they stop their drawing threads), the host last.
    std::unique_ptr<host::Host> host_;
    DirectIO direct_io_;
    bool vulkan_{}; // the GPU renderer is Vulkan's (set_renderer), not OpenGL's
    bool hdr_{};
    std::unique_ptr<Vulkan> vk_;
    std::unique_ptr<Split> split_; // after vk_: its pictures and compositor go before the Presenter and the context
    std::vector<std::unique_ptr<SessionIO>> ios_; // add_session's, open_split's
    std::vector<std::unique_ptr<Session>> sessions_;
    std::filesystem::path fonts_; // show_panel's
};

} // namespace mhf::psp
