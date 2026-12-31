// Split screen's seats (seat_hub.hpp) with a fake host: the main thread's step gives each player's SeatIO its
// controller's input, player 1 the keyboard and the mouse (in fractions of its part of the window), carries the players'
// wishes to the host, mixes their sound into the host's queue, and quit() ends every session.
#include "seat_hub.hpp"

#include "check.hpp"
#include "fake_host.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace mhf;
using psp::SeatHub;
using psp::SeatIO;

SeatHub::Layout two_players() {
    SeatHub::Layout layout; // a 960x544 window, one above the other, a border of 2
    layout.pictures = {{0, 0, 956, 268}, {0, 0, 956, 268}};
    return layout;
}

SeatHub::Layout players(int n) {
    SeatHub::Layout layout;
    layout.pictures.assign(static_cast<std::size_t>(n), {0, 0, 476, 268});
    return layout;
}

// What a game did in run_games: whether and with which controller it started.
struct Game {
    std::atomic<bool> started{false}, ended{false};
    host::GamepadInfo pad;
    std::mutex mutex;
    std::vector<std::string> prompts; // what its seat showed while waiting (on its thread)
    void shown(const std::string &prompt) {
        std::lock_guard lock(mutex);
        prompts.push_back(prompt);
    }
    std::size_t shown_count() {
        std::lock_guard lock(mutex);
        return prompts.size();
    }
};

// Players joining (run_games): player 1's game starts at once with the controller the program was started with; player
// 2's only once a controller presses Cross, and with that controller (its owner's name and profile); its seat shows the
// name of the controller that would join it until then.
void games_join() {
    test::FakeHost host;
    host.set_window(960, 544);
    host.plug(11, "Alex", "user-11");
    host.plug(12, "Sam", "user-12");
    host.set_initial(11);
    SeatHub hub(2, two_players());
    std::array<Game, 2> games;
    std::atomic<bool> second_started_before_join{false};
    std::atomic<bool> joined{false};
    SeatHub::Games run;
    run.start = [&](int k, const host::GamepadInfo &pad) {
        Game &g = games[static_cast<std::size_t>(k)];
        g.pad = pad;
        g.started = true;
        if (k == 1 && !joined) second_started_before_join = true;
        // Player 1 plays until player 2 has come and gone.
        while (k == 0 && !games[1].ended && !hub.quitting()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        g.ended = true;
        return k == 0 ? 3 : 5;
    };
    run.waiting = [&](int k, const std::string &prompt) { games[static_cast<std::size_t>(k)].shown(prompt); };
    int step = 0, pressed_at = -1;
    std::string seen_prompt;
    run.poll = [&] {
        ++step;
        // Sam presses Cross once player 2's seat has shown its prompt a while (whenever its thread got to it).
        if (pressed_at < 0 && step > 20 && games[1].shown_count() > 0) {
            seen_prompt = hub.prompt(1);
            host::GamepadState cross;
            cross.south = true;
            joined = true;
            host.press(12, cross);
            pressed_at = step;
        }
        if (pressed_at > 0 && step == pressed_at + 2) host.press(12, {});
        return step < 5000; // a safety net: the window "closes" after ~20 s
    };
    const int first = hub.run_games(host, std::move(run));
    MHF_CHECK(first == 3);
    MHF_CHECK(step < 5000);
    MHF_CHECK(games[0].started && games[1].started && games[1].ended);
    MHF_CHECK(!second_started_before_join);
    MHF_CHECK(games[0].pad.id == 11 && games[0].pad.name == "Alex" && games[0].pad.profile == "user-11");
    MHF_CHECK(games[1].pad.id == 12 && games[1].pad.name == "Sam" && games[1].pad.profile == "user-12");
    MHF_CHECK(hub.seats().pad(0) == 11 && hub.seats().pad(1) == 12);
    MHF_CHECK(seen_prompt == "Sam: press Cross to play");
    MHF_CHECK(games[0].prompts.empty());
    MHF_CHECK(!games[1].prompts.empty() && games[1].prompts.back() == "Sam: press Cross to play");
    MHF_CHECK(hub.prompt(1).empty());
}

// Seats nobody joins: they show what to press (no controller to name), never start, and everything ends once player 1's
// game has ended. A desktop host names no initial controller: player 1 starts without one.
void games_never_join() {
    test::FakeHost host;
    host.set_window(960, 544);
    SeatHub hub(3, players(3));
    std::array<Game, 3> games;
    SeatHub::Games run;
    run.start = [&](int k, const host::GamepadInfo &pad) {
        Game &g = games[static_cast<std::size_t>(k)];
        g.pad = pad;
        g.started = true;
        // Player 1 plays until the other seats have shown what to press.
        for (int i = 0; i < 5000 && (games[1].shown_count() == 0 || games[2].shown_count() == 0); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return 0;
    };
    run.waiting = [&](int k, const std::string &prompt) { games[static_cast<std::size_t>(k)].shown(prompt); };
    int step = 0;
    run.poll = [&] { return ++step < 5000; };
    const int first = hub.run_games(host, std::move(run));
    MHF_CHECK(first == 0 && step < 5000);
    MHF_CHECK(games[0].started && games[0].pad.id == 0 && games[0].pad.profile.empty());
    MHF_CHECK(!games[1].started && !games[2].started);
    MHF_CHECK(!games[2].prompts.empty() && games[2].prompts.front() == "Press Cross on a controller to play");
    MHF_CHECK(hub.quitting());

    // The window closed: every game ends, the waiting seats too.
    test::FakeHost host2;
    host2.set_window(960, 544);
    SeatHub hub2(2, two_players());
    std::atomic<bool> stopped{false};
    SeatHub::Games run2;
    run2.start = [&](int, const host::GamepadInfo &) {
        while (!hub2.quitting()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        stopped = true;
        return 7;
    };
    int step2 = 0;
    run2.poll = [&] { return ++step2 < 20; };
    MHF_CHECK(hub2.run_games(host2, std::move(run2)) == 7);
    MHF_CHECK(stopped);

    // At once: every game starts without a controller (Shell::run with the players' mains).
    test::FakeHost host3;
    host3.set_window(960, 544);
    SeatHub hub3(2, two_players());
    std::atomic<int> started{0};
    SeatHub::Games run3;
    run3.at_once = true;
    run3.start = [&](int, const host::GamepadInfo &) {
        ++started;
        return 0;
    };
    MHF_CHECK(hub3.run_games(host3, std::move(run3)) == 0);
    MHF_CHECK(started == 2);
}

// Drop-in: a player leaves (their game ends through SeatIO::poll, on its own thread) and their seat is free again: a
// Cross still held does not join again, a new press does, and starts a new game on the same seat. Joining and leaving
// run their hooks on the seat's thread around the game. Quitting while a player is still joining ends them too, and
// player 1's game ending ends every game.
void games_drop_in() {
    test::FakeHost host;
    host.set_window(960, 544);
    host.plug(11, "Alex", "user-11");
    host.plug(12, "Sam", "user-12");
    host.plug(13, "Kim", "user-13");
    host.set_initial(11);
    SeatHub hub(4, players(4));
    std::mutex mutex;
    std::vector<std::string> events; // in order: "joined 2", "start 2", "end 2", "left 2"
    const auto log = [&](std::string e) {
        std::lock_guard lock(mutex);
        events.push_back(std::move(e));
    };
    const auto count = [&](const std::string &e) {
        std::lock_guard lock(mutex);
        return std::count(events.begin(), events.end(), e);
    };
    std::array<std::atomic<std::uint64_t>, 4> pads{};
    std::atomic<bool> can_leave_first{true}, can_leave_second{false}, mid_join_ended{false};
    SeatHub::Games run;
    run.drop_in = true;
    run.joined = [&](int k, const host::GamepadInfo &) {
        log("joined " + std::to_string(k + 1));
        // Player 3 is still joining (a layout change, picking a save) when the program quits.
        while (k == 2 && !hub.quitting()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    run.left = [&](int k) { log("left " + std::to_string(k + 1)); };
    run.start = [&](int k, const host::GamepadInfo &pad) {
        log("start " + std::to_string(k + 1));
        pads[static_cast<std::size_t>(k)] = pad.id;
        SeatIO io(hub, k);
        if (k == 0) can_leave_first = io.can_leave();
        if (k == 1) can_leave_second = io.can_leave();
        while (io.poll()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (k == 2) mid_join_ended = true;
        log("end " + std::to_string(k + 1));
        return k == 0 ? 4 : 0;
    };
    host::GamepadState cross;
    cross.south = true;
    int step = 0, phase = 0, at = 0;
    std::vector<std::string> waiting_alone; // roster().waiting while only player 1 plays
    std::vector<std::string> invited_alone; // and roster().invited, just after
    run.poll = [&] {
        ++step;
        switch (phase) {
        case 0: // Sam joins
            if (step > 10) {
                waiting_alone = hub.roster().waiting;
                invited_alone = hub.roster().invited;
                host.press(12, cross);
                phase = 1, at = step;
            }
            break;
        case 1: // and leaves while still holding Cross
            if (count("start 2") == 1 && step > at + 5) {
                hub.leave(1);
                phase = 2, at = step;
            }
            break;
        case 2: // the held Cross does not join again
            if (count("left 2") == 1 && step > at + 20) {
                MHF_CHECK(count("start 2") == 1);
                MHF_CHECK(hub.seats().pad(1) == 0);
                host.press(12, {});
                phase = 3, at = step;
            }
            break;
        case 3: // a new press joins the same seat again
            if (step == at + 3) host.press(12, cross);
            if (step == at + 6) host.press(12, {});
            if (count("start 2") == 2) {
                host.press(13, cross); // Kim joins as player 3 and is still joining when ...
                phase = 4, at = step;
            }
            break;
        case 4:
            if (count("joined 3") == 1 && step > at + 10) {
                hub.quit(); // ... the program quits
                phase = 5;
            }
            break;
        default: break;
        }
        return step < 10000;
    };
    const int first = hub.run_games(host, std::move(run));
    MHF_CHECK(first == 4);
    MHF_CHECK(step < 10000 && phase == 5);
    MHF_CHECK(!can_leave_first && can_leave_second);
    MHF_CHECK(pads[1] == 12 && pads[0] == 11);
    MHF_CHECK(count("start 2") == 2 && count("left 2") == 2 && count("end 2") == 2);
    MHF_CHECK(mid_join_ended && count("start 3") == 1 && count("left 3") == 1);
    MHF_CHECK(count("start 4") == 0);
    MHF_CHECK(waiting_alone.size() == 2 && waiting_alone[0] == "Sam" && waiting_alone[1] == "Kim");
    MHF_CHECK(invited_alone == waiting_alone); // just listed: the hint names both
    // Each seat's events in order: joined, start, end, left.
    {
        std::lock_guard lock(mutex);
        for (const char *seat : {"2", "3"}) {
            std::vector<std::string> mine;
            for (const std::string &e : events) {
                if (e.back() == seat[0]) mine.push_back(e.substr(0, e.find(' ')));
            }
            const std::array<const char *, 4> order{"joined", "start", "end", "left"};
            for (std::size_t i = 0; i < mine.size(); ++i) MHF_CHECK(mine[i] == order[i % 4]);
        }
    }

    // Player 1's game ending ends every game, the others' too.
    test::FakeHost host2;
    host2.set_window(960, 544);
    host2.plug(21, "Lee");
    host2.plug(22, "Max");
    host2.set_initial(21);
    SeatHub hub2(2, two_players());
    std::atomic<bool> second_ended{false};
    SeatHub::Games run2;
    run2.drop_in = true;
    run2.start = [&](int k, const host::GamepadInfo &) {
        if (k == 0) {
            while (!second_ended.load() && count("p2 playing") == 0 && !hub2.quitting()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return 1;
        }
        log("p2 playing");
        SeatIO io(hub2, k);
        while (io.poll()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        second_ended = true;
        return 0;
    };
    int step2 = 0;
    run2.poll = [&] {
        ++step2;
        if (step2 == 5) host2.press(22, cross);
        return step2 < 5000;
    };
    MHF_CHECK(hub2.run_games(host2, std::move(run2)) == 1);
    MHF_CHECK(second_ended && step2 < 5000 && hub2.quitting() && count("p2 playing") == 1);
}

} // namespace

// A player who signs out of the console (their profile is no longer listed; a controller that is only off stays listed
// on a console) leaves after a grace of a few seconds, as with "Leave split screen". Player 1 never does.
void signed_out_leaves() {
    test::FakeHost host;
    host.set_window(960, 544);
    SeatHub hub(2, two_players());
    host::GamepadState cross;
    cross.south = true;
    host.plug(11, "Alex", "user-11");
    host.plug(12, "Sam", "user-12");
    hub.step(host);
    host.press(11, cross);
    host.press(12, cross);
    hub.step(host);
    host.press(11, {});
    host.press(12, {});
    hub.step(host);
    MHF_CHECK(hub.seats().pad(1) == 12 && !hub.leaving(1));

    host.unplug(12); // Sam signs out
    host.unplug(11); // and so does player 1, whose game stays
    hub.step(host);
    MHF_CHECK(!hub.leaving(1)); // not at once: a user list read in between must not end a game
    std::this_thread::sleep_for(std::chrono::milliseconds(3100));
    hub.step(host);
    MHF_CHECK(hub.leaving(1) && !hub.leaving(0));
}

// The hint names a controller for a few seconds, and again only once a button is pressed on it: one that is switched off
// while its owner stays signed in does not keep the hint over the game, nor does one that comes and goes.
void hint_goes_away() {
    using psp::JoinInvites;
    JoinInvites invites;
    const JoinInvites::Clock::time_point start{std::chrono::hours(1)};
    const auto at = [start](int ms) { return start + std::chrono::milliseconds(ms); };
    const int shown = static_cast<int>(std::chrono::milliseconds(JoinInvites::kShown).count());
    MHF_CHECK(invites.invite(12, false, at(0)));
    MHF_CHECK(invites.invite(12, false, at(shown - 1)));
    MHF_CHECK(!invites.invite(12, false, at(shown)));
    MHF_CHECK(!invites.invite(12, false, at(3600 * 1000))); // still signed in an hour later, or listed again
    MHF_CHECK(invites.invite(13, false, at(3600 * 1000)));  // somebody new
    MHF_CHECK(!invites.invite(12, false, at(3600 * 1000)));
    MHF_CHECK(invites.invite(12, true, at(3601 * 1000))); // picked up again
    MHF_CHECK(invites.invite(12, false, at(3601 * 1000 + shown - 1)));
    MHF_CHECK(!invites.invite(12, false, at(3601 * 1000 + shown)));

    host::GamepadState pad;
    pad.left_x = 0.9f; // a stick drifts
    MHF_CHECK(!JoinInvites::any_button(pad));
    pad.east = true;
    MHF_CHECK(JoinInvites::any_button(pad));
}

// Controllers whose owners the host knows (a console's users): a seat whose controller is gone is kept for its player. A
// stranger pressing Cross takes a free seat, never theirs; the same user with another controller takes it back.
void profiles_keep_seats() {
    test::FakeHost host;
    host.set_window(960, 544);
    SeatHub hub(3, players(3));
    SeatIO two(hub, 1);
    host::GamepadState cross;
    cross.south = true;
    host.plug(11, "Alex", "user-11");
    host.plug(12, "Sam", "user-12");
    hub.step(host);
    host.press(11, cross);
    host.press(12, cross);
    hub.step(host);
    host.press(11, {});
    host.press(12, {});
    MHF_CHECK(hub.seats().pad(0) == 11 && hub.seats().pad(1) == 12);

    // Sam's controller goes; Kim comes. Kim could take the free seat only.
    host.unplug(12);
    host.plug(13, "Kim", "user-13");
    hub.step(host);
    MHF_CHECK(hub.seats().disconnected(1));
    MHF_CHECK(hub.roster().waiting == std::vector<std::string>{"Kim"});
    host.press(13, cross);
    hub.step(host);
    host.press(13, {});
    MHF_CHECK(hub.seats().pad(2) == 13 && hub.seats().pad(1) == 12 && hub.seats().disconnected(1));

    // Every other seat played: a stranger has no seat to take (and is not offered one), Sam's stays Sam's.
    host.plug(15, "Lee", "user-15");
    hub.step(host);
    MHF_CHECK(hub.roster().waiting.empty());
    host.press(15, cross);
    hub.step(host);
    MHF_CHECK(hub.seats().seat_of(15) == -1 && hub.seats().pad(1) == 12);
    MHF_CHECK(two.status().find("disconnected") != std::string::npos);

    // Sam with another controller: Sam's seat again, which reads it.
    host.plug(14, "Sam", "user-12");
    hub.step(host);
    MHF_CHECK(hub.roster().waiting == std::vector<std::string>{"Sam"});
    host.press(14, cross);
    hub.step(host);
    MHF_CHECK(hub.seats().pad(1) == 14 && !hub.seats().disconnected(1));
    MHF_CHECK(two.input().south && two.status().empty());
}

int main() {
    test::FakeHost host;
    host.set_window(960, 544);
    SeatHub hub(2, two_players());
    SeatIO one(hub, 0), two(hub, 1);

    // No controller yet: player 1 plays with the keyboard, player 2 is asked to join.
    host::GamepadState cross;
    cross.south = true;
    host.press_key(cross);
    hub.step(host);
    MHF_CHECK(one.input().south);
    MHF_CHECK(!two.input().south);
    MHF_CHECK(one.status().empty());
    MHF_CHECK(two.status().find("to join") != std::string::npos);
    host.press_key({});

    // Controllers join with Cross or Start, in seat order; each seat reads its own.
    host.plug(7);
    host.plug(9);
    hub.step(host); // a button held as a controller comes does not join
    host.press(7, cross);
    hub.step(host);
    MHF_CHECK(hub.seats().pad(0) == 7);
    MHF_CHECK(one.status().empty());
    host::GamepadState start;
    start.start = true;
    host.press(7, {});
    host.press(9, start);
    hub.step(host);
    MHF_CHECK(hub.seats().pad(1) == 9);
    MHF_CHECK(two.status().empty());
    host::GamepadState up;
    up.up = true;
    host.press(9, up);
    hub.step(host);
    MHF_CHECK(two.input().up);
    MHF_CHECK(!one.input().up);
    // Each player feels their own game, once for each time it asks.
    one.rumble(1.0f, 0.5f, 100);
    two.rumble(0.5f, 1.0f, 200);
    hub.step(host);
    hub.step(host);
    MHF_CHECK((host.rumbles == std::vector<std::pair<int, int>>{{0, 100}, {1, 200}}));
    // And has their own light, told once.
    MHF_CHECK(host.lights.empty());
    one.light(0x2FBF71);
    two.light(0xC4161C);
    hub.step(host);
    hub.step(host);
    two.light(-1);
    hub.step(host);
    MHF_CHECK((host.lights == std::vector<std::pair<int, int>>{{0, 0x2FBF71}, {1, 0xC4161C}, {1, -1}}));

    // A controller that is gone: its seat reads idle and says so; it plays again when it is back.
    host.unplug(9);
    hub.step(host);
    MHF_CHECK(!two.input().up);
    MHF_CHECK(two.status().find("disconnected") != std::string::npos);
    host.plug(9);
    host.press(9, up);
    hub.step(host);
    MHF_CHECK(two.input().up);
    MHF_CHECK(two.status().empty());

    // The keyboard's events are player 1's.
    host.type({host::KeyEvent::Kind::Escape, {}});
    hub.step(host);
    MHF_CHECK(two.take_key_events().empty());
    const auto keys = one.take_key_events();
    MHF_CHECK(keys.size() == 1 && keys.front().kind == host::KeyEvent::Kind::Escape);
    MHF_CHECK(one.take_key_events().empty());

    // The mouse too, in fractions of player 1's part of the window (the top half, within the border).
    one.set_mouse_events(true);
    two.set_mouse_events(false); // not player 2's to change
    hub.step(host);
    MHF_CHECK(host.mouse_events_on());
    host.click({host::MouseEvent::Kind::Down, 0.5f, 0.25f, 0, false});
    hub.step(host);
    const auto mice = one.take_mouse_events();
    MHF_CHECK(mice.size() == 1);
    if (!mice.empty()) {
        MHF_CHECK(std::fabs(mice.front().x - 0.5f) < 0.01f);
        MHF_CHECK(std::fabs(mice.front().y - 0.5f) < 0.01f);
    }
    MHF_CHECK(two.take_mouse_events().empty());
    one.set_text_input(true);
    one.set_relative_mouse(true);
    two.set_text_input(false);
    hub.step(host);
    MHF_CHECK(host.text_input);
    MHF_CHECK(host.relative_mouse);

    // Where each player is shown: its part of the window, and the size of its picture.
    const host::Host::WindowRect top = one.view_rect(), bottom = two.view_rect();
    MHF_CHECK(top.x == 2 && top.y == 2 && top.width == 956 && top.height == 268);
    MHF_CHECK(bottom.x == 2 && bottom.y == 274 && bottom.width == 956 && bottom.height == 268);
    int w = 0, h = 0;
    two.view_pixel_size(w, h);
    MHF_CHECK(w == 956 && h == 268);

    // Bindings: each seat its own controller's, the keyboard's player 1's.
    host::PadBindings swapped;
    swapped.south = "east";
    swapped.east = "south";
    two.set_padmap(swapped);
    hub.step(host);
    MHF_CHECK(host.seat_padmap(1) == swapped);
    MHF_CHECK(!(host.seat_padmap(0) == swapped));

    // Fullscreen and the clipboard are player 1's; the clipboard waits for the main thread.
    two.toggle_fullscreen();
    one.toggle_fullscreen();
    hub.step(host);
    MHF_CHECK(host.fullscreen_toggles == 1);
    {
        std::atomic<bool> done{false};
        bool set = false, set_two = true;
        std::string read;
        std::thread session([&] {
            set = one.set_clipboard_text("ABCD-1234");
            read = one.clipboard_text();
            set_two = two.set_clipboard_text("nope");
            done = true;
        });
        while (!done) {
            hub.step(host);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        session.join();
        MHF_CHECK(set);
        MHF_CHECK(read == "ABCD-1234");
        MHF_CHECK(!set_two);
        MHF_CHECK(host.clipboard == "ABCD-1234");
    }

    // Rebinding: what a seat's controller pressed goes to that seat only.
    two.set_capture(true);
    hub.step(host);
    MHF_CHECK(host.capturing());
    host.capture(9, {true, "north"});
    host.capture(7, {true, "west"});
    hub.step(host);
    const auto captured = two.take_captured();
    MHF_CHECK(captured.size() == 1 && captured.front().name == "north");
    MHF_CHECK(one.take_captured().empty());
    two.set_capture(false);
    hub.step(host);
    MHF_CHECK(!host.capturing());

    // The sound: each player's ring, mixed into the host's queue, which is kept at the cushion. What a session sees as
    // queued is its ring and the host's queue.
    {
        const std::vector<std::int16_t> a(2000, 1000), b(2000, 2000); // 1000 frames each
        const std::size_t before = host.audio.size();
        host.play(host.queued_audio_frames());
        std::this_thread::sleep_for(std::chrono::milliseconds(30)); // real time enough for the whole cushion
        one.queue_audio(a.data(), 1000);
        two.queue_audio(b.data(), 1000);
        MHF_CHECK(one.queued_audio_frames() >= 1000);
        hub.step(host);
        MHF_CHECK(host.queued_audio_frames() == SeatHub::kDeviceCushion);
        MHF_CHECK(host.audio.size() == before + SeatHub::kDeviceCushion * 2);
        // Two players at kSharedWeight each, then silence once the rings ran dry.
        const auto expected = static_cast<std::int16_t>(std::lround(3000 * host::AudioMixer::kSharedWeight));
        MHF_CHECK(std::abs(host.audio[before] - expected) <= 1);
        MHF_CHECK(std::abs(host.audio[before + 1999] - expected) <= 1);
        MHF_CHECK(host.audio[before + 2000] == 0);
        MHF_CHECK(one.queued_audio_frames() == SeatHub::kDeviceCushion);
        host.play(500);
        hub.step(host); // no faster than real time: only what the time since allows
        MHF_CHECK(host.queued_audio_frames() < SeatHub::kDeviceCushion);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        hub.step(host);
        MHF_CHECK(host.queued_audio_frames() == SeatHub::kDeviceCushion);
        MHF_CHECK(hub.audio_dropped(0) == 0 && hub.audio_dropped(1) == 0);
    }

    // Sessions on their own threads read while the main thread steps.
    {
        std::atomic<bool> stop{false};
        std::atomic<int> reads{0};
        std::vector<std::thread> sessions;
        for (SeatIO *io : {&one, &two}) {
            sessions.emplace_back([&, io] {
                const std::vector<std::int16_t> chunk(441 * 2, 0);
                while (!stop) {
                    (void)io->input();
                    (void)io->view_rect();
                    io->queue_audio(chunk.data(), 441);
                    ++reads;
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            });
        }
        for (int i = 0; i < 50; ++i) {
            hub.step(host);
            host.play(441);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        stop = true;
        for (std::thread &t : sessions) t.join();
        MHF_CHECK(reads > 0);
    }

    // Quitting ends every session, and a call waiting for the main thread comes back.
    MHF_CHECK(one.poll() && two.poll());
    hub.quit();
    MHF_CHECK(!one.poll() && !two.poll());
    MHF_CHECK(one.clipboard_text().empty());
    MHF_CHECK(!one.set_clipboard_text("late"));
    hub.step(host); // the main thread goes on until every game ended
    MHF_CHECK(host.clipboard == "ABCD-1234");

    games_join();
    games_never_join();
    games_drop_in();
    profiles_keep_seats();
    signed_out_leaves();
    hint_goes_away();
    return test::finish("seat_hub");
}
