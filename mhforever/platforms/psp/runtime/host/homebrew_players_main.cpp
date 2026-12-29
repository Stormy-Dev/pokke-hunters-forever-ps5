// Runner for split screen through the frontend (Vulkan only): a recompiled homebrew program played by <n> players at once,
// the way a game's main does it (Frontend::open_players, player(k).attach, run_players): one runtime per player on a
// thread of its own, each session reaching the host through its seat, the pictures composed into the window, the sound
// mixed. With --players 1 the same calls play alone, exactly as open() and the game's main thread would.
//
// usage: <runner> <program.elf> --memstick <dir> [--players <n>] [--rounds <r>] [--shows-picture] [--join] [--drop-in]
//
// Checks, every round: each player's program ends as it does alone (exit code 0, what it wrote ends the same way), and
// with several players: pictures were composed, each player's last picture is there (not all black with
// --shows-picture), the players without a controller are asked to join (the headless host has none: player 1 plays
// with the keyboard), the sound was mixed and no player's ring overflowed. Every round makes a new frontend: --rounds
// shows that starting and ending never hangs. Prints "players: ..." at the end; exits with 77 (CTest SKIP_RETURN_CODE)
// when there is no Vulkan.
//
// --join plays as players join (Frontend::run_players with a start function): two virtual SDL controllers come once
// player 1's game runs; the first presses Cross (it takes player 1's seat, whose game runs already), then the second
// (player 2's game starts with it, and player 1's waits for it). Checks that player 2's game starts only after its
// controller joined and with it, that the players after it never start and show what to press in their part of the
// window, and that everything ends once the games that started have ended.
//
// --drop-in plays as players join and leave (Frontend::open_drop_in): four virtual controllers; the first takes player
// 1's seat, the others join one after the other (the layout goes from 1 to 4 players), then players 3, 2 and 4 leave
// (3, 2, 1), player 2 joins again on the same seat and leaves again, and at last player 1 ends while player 2 is
// leaving and player 3 joining. Each player plays the program again and again until they leave. Checks at every step:
// the players shown, each one's picture there, not black, at the size of its part of the window, the hint for the
// controllers that could join while one plays, no picture left behind (vk::ViewTarget::live) and every run of the
// program that was not ended by a leave ending as it does alone.
//
// MHF_TEST_DISPLAY_RATE=<Hz>: the compositor keeps that rate and prints its [pictures] lines, as on a console.

#include "mhf/psp/generated.hpp"
#include "mhf/psp/runtime.hpp"

#include "host/host.hpp"
#include "psp_frontend.hpp"
#include "shell.hpp"
#include "vk_compositor.hpp"
#include "vk_view.hpp"

#include <SDL3/SDL.h>

#include <sys/resource.h>

#include <algorithm>
#include <array>
#include <memory>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef MHF_PROGRAM
#error "MHF_PROGRAM must name the recompiled program"
#endif
#define MHF_CONCAT2(a, b) a##b
#define MHF_CONCAT(a, b) MHF_CONCAT2(a, b)
#define MHF_STRINGIFY2(a) #a
#define MHF_STRINGIFY(a) MHF_STRINGIFY2(a)

namespace mhf::psp::generated {
const Program &MHF_CONCAT(MHF_PROGRAM, _program)();
}

namespace {

constexpr int kSkipCode = 77;

struct Player {
    int code = -1;
    std::string out;
    std::mutex mutex;
    std::atomic<bool> started{false};
    std::string pad; // --join: the name of the controller its game started with
};

// --join: SDL's virtual controllers, as a player's would come (test_sdl_seats.cpp does the same).
struct VirtualPad {
    SDL_JoystickID id{};
    SDL_Joystick *joystick{};
    explicit VirtualPad(const char *name) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = name;
        id = SDL_AttachVirtualJoystick(&desc);
        if (id != 0) joystick = SDL_OpenJoystick(id);
    }
    ~VirtualPad() {
        if (joystick != nullptr) SDL_CloseJoystick(joystick);
        if (id != 0) SDL_DetachVirtualJoystick(id);
    }
    VirtualPad(const VirtualPad &) = delete;
    VirtualPad &operator=(const VirtualPad &) = delete;
    void cross(bool down) const {
        if (joystick != nullptr) SDL_SetJoystickVirtualButton(joystick, SDL_GAMEPAD_BUTTON_SOUTH, down);
    }
};

// --join: what the controllers do, on a thread of its own while the games run: they come once player 1's game runs,
// the first presses Cross, then the second. `joined_at` is when the second pressed.
void join_script(const std::vector<Player> &results, const std::atomic<bool> &done, std::unique_ptr<VirtualPad> &one,
                 std::unique_ptr<VirtualPad> &two, std::atomic<long long> &joined_at, std::chrono::steady_clock::time_point t0) {
    const auto wait = [&done](int ms) {
        for (int i = 0; i < ms / 10 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    };
    while (!results.front().started && !done) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    one = std::make_unique<VirtualPad>("Virtual one");
    two = std::make_unique<VirtualPad>("Virtual two");
    wait(400);
    one->cross(true);
    wait(200);
    one->cross(false);
    wait(400); // player 2 must still be waiting
    joined_at = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    two->cross(true);
    wait(200);
    two->cross(false);
}

// --drop-in: one round as described at the top. Returns the failed checks, or -1 for a skip (no Vulkan).
int drop_in_round(const char *elf, const std::filesystem::path &root, const std::filesystem::path &fonts) {
    constexpr int kSeats = 4;
    int failures = 0;
    const auto fail = [&failures](const std::string &what) {
        ++failures;
        std::printf("drop-in: FAILED: %s\n", what.c_str());
    };
    struct Seat {
        std::mutex mutex;
        std::vector<std::string> outputs; // each run's, whole or cut short by leaving
        std::atomic<int> games{0}, runs{0};
    };
    std::array<Seat, kSeats> seats;
    const auto started = std::chrono::steady_clock::now();
    {
        mhf::psp::Frontend frontend;
        frontend.set_renderer("vulkan");
        if (!frontend.open_drop_in(kSeats, "players", true, 2, 2, false, mhf::psp::TextureFilter::Auto, 30)) {
            std::printf("no Vulkan: skipped\n");
            return -1;
        }
        mhf::psp::Shell &shell = frontend.shell();
        mhf::psp::SeatHub *hub = shell.seat_hub();
        if (frontend.players() != kSeats || hub == nullptr) {
            std::printf("drop-in: %d seats opened\n", frontend.players());
            return 1;
        }
        int window_w = 0, window_h = 0;
        shell.host().window_pixel_size(window_w, window_h);
        // A player's game: the program again and again, until they leave (or everything ends).
        const auto play = [&](int k, const mhf::host::GamepadInfo &) -> int {
            Seat &seat = seats[static_cast<std::size_t>(k)];
            ++seat.games;
            for (;;) {
                const std::filesystem::path memstick = root / ("p" + std::to_string(k + 1));
                std::error_code ec;
                std::filesystem::remove_all(memstick, ec);
                std::filesystem::create_directories(memstick, ec);
                auto out = std::make_shared<std::string>();
                auto out_mutex = std::make_shared<std::mutex>();
                {
                    mhf::psp::RuntimeOptions options;
                    options.memstick_root = memstick;
                    options.font_directory = fonts;
                    options.console = [out, out_mutex](int fd, std::string_view text) {
                        if (fd != 1) {
                            std::fwrite(text.data(), 1, text.size(), stderr);
                            return;
                        }
                        std::lock_guard lock(*out_mutex);
                        out->append(text);
                    };
                    mhf::psp::Runtime runtime{options};
                    runtime.load_elf(elf);
                    frontend.player(k).attach(runtime);
                    const auto &program = mhf::psp::generated::MHF_CONCAT(MHF_PROGRAM, _program)();
                    runtime.run(program, std::string("ms0:/PSP/GAME/") + MHF_STRINGIFY(MHF_PROGRAM) + "/EBOOT.PBP");
                }
                ++seat.runs;
                {
                    std::lock_guard lock(seat.mutex);
                    std::lock_guard out_lock(*out_mutex);
                    seat.outputs.push_back(*out);
                }
                if (hub->leaving(k) || hub->quitting()) return 0;
            }
        };
        std::atomic<bool> done{false};
        std::array<std::unique_ptr<VirtualPad>, kSeats> pads;
        // What the controllers do, and the checks at each step (on a thread of its own while the games run).
        std::thread script([&] {
            const auto wait_for = [&done](const std::function<bool()> &ready, int ms) {
                for (int i = 0; i < ms / 10 && !done; ++i) {
                    if (ready()) return true;
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                return ready();
            };
            // A controller presses Cross to join `seat`, once the seat waits for a player (its prompt is shown only after
            // the main thread let the last player's controller go: a press while it still holds it would not count).
            const auto press = [&](int pad, int seat = -1) {
                if (seat >= 0 && !wait_for([&] { return !hub->prompt(seat).empty(); }, 20000)) {
                    fail("seat " + std::to_string(seat + 1) + " never waited for a player");
                }
                pads[static_cast<std::size_t>(pad)]->cross(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                pads[static_cast<std::size_t>(pad)]->cross(false);
            };
            // The layout shows `shown`, every one of them drawing at the size of its part of the window, and no picture is
            // left over (the players', the panel and the hint).
            const auto layout_is = [&](const std::vector<int> &shown, const char *step) {
                if (!wait_for([&] { return shell.shown_players() == shown; }, 20000)) {
                    fail(std::string(step) + ": the layout does not show the players expected");
                    return;
                }
                const int n = static_cast<int>(shown.size());
                for (int i = 0; i < n; ++i) {
                    const int k = shown[static_cast<std::size_t>(i)];
                    const mhf::psp::ViewRect rect = mhf::psp::vk::Compositor::view_rect(n, i, window_w, window_h);
                    std::vector<std::uint32_t> picture;
                    std::uint32_t w = 0, h = 0;
                    std::size_t lit = 0;
                    const bool drawn = wait_for([&] {
                        picture.clear();
                        lit = 0;
                        if (!shell.read_player_picture(k, picture, w, h)) return false;
                        for (const std::uint32_t px : picture) lit += (px & 0x00FFFFFFu) != 0 ? 1u : 0u;
                        return lit > 0 && seats[static_cast<std::size_t>(k)].runs > 0;
                    }, 20000);
                    std::printf("drop-in: %s: player %d's picture %ux%u (its part %dx%d), %zu pixels not black\n", step, k + 1, w, h,
                                rect.width, rect.height, lit);
                    if (!drawn || static_cast<int>(w) != rect.width || static_cast<int>(h) != rect.height) {
                        fail(std::string(step) + ": player " + std::to_string(k + 1) + "'s picture");
                    }
                }
                const int expected = n + 2; // the players', the panel's and the hint's
                if (!wait_for([&] { return mhf::psp::vk::ViewTarget::live() == expected; }, 5000)) {
                    fail(std::string(step) + ": " + std::to_string(mhf::psp::vk::ViewTarget::live()) + " pictures, " +
                         std::to_string(expected) + " expected");
                }
            };
            while (seats[0].games == 0 && !done) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            for (int i = 0; i < kSeats; ++i) {
                const std::string name = "Virtual " + std::to_string(i + 1);
                pads[static_cast<std::size_t>(i)] = std::make_unique<VirtualPad>(name.c_str());
            }
            layout_is({0}, "player 1 alone");
            // The first controller takes player 1's seat; while one plays, the hint names the controllers that could join.
            if (!wait_for([&] { return shell.join_hint().find("Virtual 1") != std::string::npos; }, 5000)) {
                fail("no hint for the controllers that could join: \"" + shell.join_hint() + "\"");
            }
            std::printf("drop-in: hint \"%s\"\n", shell.join_hint().c_str());
            press(0);
            press(1, 1);
            layout_is({0, 1}, "player 2 joined");
            press(2, 2);
            layout_is({0, 1, 2}, "player 3 joined");
            press(3, 3);
            layout_is({0, 1, 2, 3}, "player 4 joined");
            if (!shell.join_hint().empty()) fail("a hint with four players");
            hub->leave(2);
            layout_is({0, 1, 3}, "player 3 left");
            hub->leave(1);
            layout_is({0, 3}, "player 2 left");
            hub->leave(3);
            layout_is({0}, "player 4 left");
            // Player 2's controller joins again: the first free seat, player 2's, and a new game there.
            press(1, 1);
            layout_is({0, 1}, "player 2 joined again");
            if (seats[1].games != 2) fail("player 2's seat did not start a new game");
            hub->leave(1);
            layout_is({0}, "player 2 left again");
            press(1, 1);
            layout_is({0, 1}, "player 2 joined a third time");
            // The end while player 2 is leaving and player 3 joining.
            hub->leave(1);
            pads[2]->cross(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            hub->leave(0);
            pads[2]->cross(false);
        });
        const int first = frontend.run_players(play);
        done = true;
        script.join();
        const mhf::psp::Shell::ComposeCost cost = shell.compose_cost();
        std::printf("drop-in: player 1's result %d, %llu pictures composed, %.2f ms each, the longest %.2f ms\n", first,
                    static_cast<unsigned long long>(cost.pictures),
                    cost.pictures > 0 ? cost.total_us / 1000.0 / static_cast<double>(cost.pictures) : 0.0, cost.longest_us / 1000.0);
        if (cost.pictures == 0) fail("nothing composed");
    }
    if (mhf::psp::vk::ViewTarget::live() != 0) fail(std::to_string(mhf::psp::vk::ViewTarget::live()) + " pictures left after the end");
    // Every run that was not cut short by leaving ended as the program does alone; every player played.
    std::string whole;
    for (int k = 0; k < kSeats; ++k) {
        for (const std::string &out : seats[static_cast<std::size_t>(k)].outputs) {
            if (out.find("motiontest: done") != std::string::npos && whole.empty()) whole = out;
        }
    }
    int complete = 0, cut = 0;
    for (int k = 0; k < kSeats; ++k) {
        Seat &seat = seats[static_cast<std::size_t>(k)];
        std::printf("drop-in: player %d: %d game(s), %d run(s)\n", k + 1, seat.games.load(), seat.runs.load());
        if (seat.games == 0) fail("player " + std::to_string(k + 1) + " never played");
        for (const std::string &out : seat.outputs) {
            if (out.find("motiontest: done") == std::string::npos) {
                ++cut;
                if (whole.compare(0, out.size(), out) != 0) fail("player " + std::to_string(k + 1) + ": a cut run wrote something else");
                continue;
            }
            ++complete;
            if (out != whole) fail("player " + std::to_string(k + 1) + ": a run ended otherwise:\n" + out);
        }
    }
    if (complete == 0) fail("no run of the program ended");
    std::fwrite(whole.data(), 1, whole.size(), stdout);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("drop-in: a round in %.2f s, %d runs whole, %d cut short by leaving%s\n", seconds, complete, cut,
                failures != 0 ? ", with failures" : "");
    return failures;
}

// --alone <runs> (measuring, no checks): player 1 plays the program <runs> times in a row alone, through the one-player
// path (Frontend::open) or, with --drop-in, through drop-in's picture and compositor; prints the time it took, the CPU
// time the process used and what the compositor did. Run it with MHF_FPS=120 to compare the two at 120 pictures a second.
int alone_round(const char *elf, const std::filesystem::path &root, const std::filesystem::path &fonts, bool drop_in, int runs) {
    const auto cpu = [] {
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        return static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
               static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
    };
    mhf::psp::Frontend frontend;
    frontend.set_renderer("vulkan");
    const bool opened = drop_in ? frontend.open_drop_in(4, "players", true, 2, 2, false, mhf::psp::TextureFilter::Auto, 120)
                                : frontend.open("players", true, 2, true, 2, false, mhf::psp::TextureFilter::Auto, 120);
    if (!opened) {
        std::printf("no Vulkan: skipped\n");
        return -1;
    }
    const double cpu0 = cpu();
    const auto t0 = std::chrono::steady_clock::now();
    frontend.run_players([&](int k, const mhf::host::GamepadInfo &) -> int {
        for (int r = 0; r < runs && k == 0; ++r) {
            const std::filesystem::path memstick = root / "alone";
            std::error_code ec;
            std::filesystem::create_directories(memstick, ec);
            mhf::psp::RuntimeOptions options;
            options.memstick_root = memstick;
            options.font_directory = fonts;
            options.console = [](int, std::string_view) {};
            mhf::psp::Runtime runtime{options};
            runtime.load_elf(elf);
            frontend.player(k).attach(runtime);
            const auto &program = mhf::psp::generated::MHF_CONCAT(MHF_PROGRAM, _program)();
            runtime.run(program, std::string("ms0:/PSP/GAME/") + MHF_STRINGIFY(MHF_PROGRAM) + "/EBOOT.PBP");
        }
        return 0;
    });
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const mhf::psp::Shell::ComposeCost cost = frontend.shell().compose_cost();
    std::printf("alone (%s): %d runs in %.2f s, CPU %.2f s; %llu pictures composed (%.1f a second), %.3f ms each, the longest %.2f ms\n",
                drop_in ? "drop-in, through the compositor" : "one-player path", runs, seconds, cpu() - cpu0,
                static_cast<unsigned long long>(cost.pictures), static_cast<double>(cost.pictures) / seconds,
                cost.pictures > 0 ? cost.total_us / 1000.0 / static_cast<double>(cost.pictures) : 0.0, cost.longest_us / 1000.0);
    return 0;
}

// One round: a new frontend, <players> games, everything ended and destroyed. Returns the failed checks, or -1 for a
// skip (no Vulkan).
int round(const char *elf, const std::filesystem::path &root, const std::filesystem::path &fonts, int players,
          bool shows_picture, bool join) {
    std::vector<Player> results(static_cast<std::size_t>(players));
    std::atomic<long long> joined_at{-1}, second_started_at{-1};
    int failures = 0;
    const auto started = std::chrono::steady_clock::now();
    {
        mhf::psp::Frontend frontend;
        frontend.set_renderer("vulkan");
        if (!frontend.open_players(players, "players", true, 2, 2, false, mhf::psp::TextureFilter::Auto, 30)) {
            std::printf("no Vulkan: skipped\n");
            return -1;
        }
        if (frontend.players() != players) {
            std::printf("players: %d players asked, %d opened\n", players, frontend.players());
            return 1;
        }
        std::vector<std::function<int()>> mains;
        for (int k = 0; k < players; ++k) {
            mains.emplace_back([&, k]() -> int {
                Player &p = results[static_cast<std::size_t>(k)];
                p.started = true;
                const std::filesystem::path memstick = root / ("p" + std::to_string(k + 1));
                std::error_code ec;
                std::filesystem::remove_all(memstick, ec);
                std::filesystem::create_directories(memstick, ec);
                mhf::psp::RuntimeOptions options;
                options.memstick_root = memstick;
                options.font_directory = fonts;
                options.console = [&p](int fd, std::string_view text) {
                    if (fd != 1) {
                        std::fwrite(text.data(), 1, text.size(), stderr);
                        return;
                    }
                    std::lock_guard lock(p.mutex);
                    p.out.append(text);
                };
                mhf::psp::Runtime runtime{options};
                runtime.load_elf(elf);
                frontend.player(k).attach(runtime);
                const auto &program = mhf::psp::generated::MHF_CONCAT(MHF_PROGRAM, _program)();
                p.code = runtime.run(program, std::string("ms0:/PSP/GAME/") + MHF_STRINGIFY(MHF_PROGRAM) + "/EBOOT.PBP");
                return p.code;
            });
        }
        int first = 0;
        if (join) {
            const auto t0 = std::chrono::steady_clock::now();
            std::atomic<bool> done{false};
            std::unique_ptr<VirtualPad> one, two;
            std::thread script([&] { join_script(results, done, one, two, joined_at, t0); });
            first = frontend.run_players([&](int k, const mhf::host::GamepadInfo &pad) -> int {
                Player &p = results[static_cast<std::size_t>(k)];
                p.pad = pad.name;
                if (k == 1) {
                    second_started_at = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
                }
                const int code = mains[static_cast<std::size_t>(k)]();
                // Player 1's game ends only once player 2's started, so that every game is still there to join.
                for (int i = 0; k == 0 && i < 1000 && !results[1].started; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
                return code;
            });
            done = true;
            script.join();
        } else {
            first = frontend.run_players(std::move(mains));
        }
        if (first != results.front().code) {
            ++failures;
            std::printf("players: run_players gave %d, player 1's program %d\n", first, results.front().code);
        }

        mhf::psp::Shell &shell = frontend.shell();
        if (players > 1) {
            mhf::psp::SeatHub *hub = shell.seat_hub();
            const std::uint64_t composed = shell.composed_pictures();
            std::printf("players: %llu pictures composed, sound: %llu frames mixed, %llu missing\n",
                        static_cast<unsigned long long>(composed),
                        static_cast<unsigned long long>(hub != nullptr ? hub->audio_stats().mixed : 0),
                        static_cast<unsigned long long>(hub != nullptr ? hub->audio_stats().starved : 0));
            // The sound: mixed in real time from every player's ring, which ran dry only while the games started and
            // ended (a fifth of it at most). MHF_TEST_SLOW=1 (sanitizers): what comes too late is not judged, nor the notice below.
            const bool in_time = std::getenv("MHF_TEST_SLOW") == nullptr;
            if (hub == nullptr || composed == 0 || hub->audio_stats().mixed == 0 ||
                (in_time && hub->audio_stats().starved * 5 > hub->audio_stats().mixed * static_cast<std::uint64_t>(players))) {
                ++failures;
                std::printf("players: nothing composed, no sound mixed or too little sound from the games\n");
            }
            std::vector<std::uint32_t> first_picture;
            for (int k = 0; k < players && hub != nullptr; ++k) {
                std::vector<std::uint32_t> picture;
                std::uint32_t w = 0, h = 0;
                std::size_t lit = 0;
                const bool read = shell.read_player_picture(k, picture, w, h);
                for (const std::uint32_t px : picture) lit += (px & 0x00FFFFFFu) != 0 ? 1u : 0u;
                const std::string status = hub->status(k);
                const std::uint64_t dropped = hub->audio_dropped(k);
                // A ring overflows only while the main thread does not step (a machine busy with other work, ctest -j):
                // as with the sound missing above, a fifth of what was mixed at most.
                const bool dropped_much = in_time && dropped * 5 > hub->audio_stats().mixed;
                // The same program shows the same picture: where player k's differs from player 1's, it shows the
                // notice asking it to join.
                if (k == 0) first_picture = picture;
                std::size_t notice = 0;
                for (std::size_t i = 0; i < picture.size() && i < first_picture.size(); ++i) notice += picture[i] != first_picture[i] ? 1u : 0u;
                std::printf("players: player %d: picture %ux%u with %zu pixels not black, status \"%s\" (%zu pixels of it shown), "
                            "sound dropped %llu\n",
                            k + 1, w, h, lit, status.c_str(), notice, static_cast<unsigned long long>(dropped));
                if (join) {
                    // Players 1 and 2 played; the others never started and show what to press.
                    const std::string prompt = hub->prompt(k);
                    std::printf("players: player %d: prompt \"%s\", controller \"%s\"\n", k + 1, prompt.c_str(),
                                results[static_cast<std::size_t>(k)].pad.c_str());
                    const bool played = k < 2;
                    if (!read || lit == 0 || dropped_much || results[static_cast<std::size_t>(k)].started != played ||
                        prompt.empty() == !played || (!played && prompt != "Press Cross on a controller to play") ||
                        (k == 1 && results[1].pad != "Virtual two")) {
                        ++failures;
                    }
                    continue;
                }
                const bool asked_to_join = status.find("to join") != std::string::npos;
                if (!read || (shows_picture && lit == 0) || dropped_much || asked_to_join != (k > 0) ||
                    (in_time && shows_picture && asked_to_join && notice == 0)) {
                    ++failures;
                }
            }
        } else if (shell.seat_hub() != nullptr) {
            ++failures;
            std::printf("players: one player went through split screen\n");
        }
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    if (join) {
        // Player 2's game started only after its controller pressed Cross.
        std::printf("players: player 2's controller pressed Cross at %lld ms, its game started at %lld ms\n", joined_at.load(),
                    second_started_at.load());
        if (joined_at < 0 || second_started_at < joined_at) ++failures;
    }
    for (int k = 0; k < (join ? std::min(players, 2) : players); ++k) {
        const Player &p = results[static_cast<std::size_t>(k)];
        const Player &first = results.front();
        if (p.code != 0 || p.out.empty() || p.out != first.out) {
            ++failures;
            std::fprintf(stderr, "player %d: exit code %d\n--- its output:\n%s---\n", k + 1, p.code, p.out.c_str());
        }
    }
    std::fwrite(results.front().out.data(), 1, results.front().out.size(), stdout);
    std::printf("players: a round of %d in %.2f s%s\n", players, seconds, failures != 0 ? ", with failures" : "");
    return failures;
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <program.elf> --memstick <dir> [--players <n>] [--rounds <r>] [--shows-picture] [--join]\n",
                     argv[0]);
        return 2;
    }
    std::filesystem::path root = "memstick-players";
    int players = 2, rounds = 1;
    bool shows_picture = false, join = false, drop_in = false;
    int alone = 0;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--memstick") == 0 && i + 1 < argc) {
            root = argv[++i];
        } else if (std::strcmp(argv[i], "--players") == 0 && i + 1 < argc) {
            players = std::clamp(std::atoi(argv[++i]), 1, 4);
        } else if (std::strcmp(argv[i], "--rounds") == 0 && i + 1 < argc) {
            rounds = std::max(std::atoi(argv[++i]), 1);
        } else if (std::strcmp(argv[i], "--shows-picture") == 0) {
            shows_picture = true;
        } else if (std::strcmp(argv[i], "--join") == 0) {
            join = true;
        } else if (std::strcmp(argv[i], "--drop-in") == 0) {
            drop_in = true;
        } else if (std::strcmp(argv[i], "--alone") == 0 && i + 1 < argc) {
            alone = std::max(std::atoi(argv[++i]), 1);
        } else {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    // As on a console whose display's rate is known: the compositor keeps it, and tells what every view showed.
    static std::uint64_t period = 0;
    if (const char *rate = std::getenv("MHF_TEST_DISPLAY_RATE"); rate != nullptr && std::atof(rate) > 0.0) {
        period = static_cast<std::uint64_t>(1e9 / std::atof(rate));
        mhf::psp::vk::display_period_hook = [] { return period; };
    }
    const std::filesystem::path fonts = std::filesystem::absolute(argv[0]).parent_path() / "fonts";
    if (alone > 0) return alone_round(argv[1], root, fonts, drop_in, alone) < 0 ? kSkipCode : 0;
    int failures = 0;
    for (int r = 0; r < rounds; ++r) {
        const int f = drop_in ? drop_in_round(argv[1], root, fonts) : round(argv[1], root, fonts, players, shows_picture, join && players > 1);
        if (f < 0) return kSkipCode;
        failures += f;
    }
    if (failures != 0) {
        std::printf("players: %d check(s) failed\n", failures);
        return 1;
    }
    if (drop_in) {
        std::printf("drop-in: %d round(s), players joined and left, every game ended as alone and everything shut down\n", rounds);
        return 0;
    }
    std::printf("players: %d player(s), %d round(s), every game ended as alone and everything shut down\n", players, rounds);
    return 0;
}
