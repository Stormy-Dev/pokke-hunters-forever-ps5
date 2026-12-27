// Split-screen seats: who joins which seat, controllers that go and come back, and the host's seat API as a host without
// seats keeps it (a fake host; no window, no game data).

#include "host/seat_map.hpp"

#include "check.hpp"
#include "fake_host.hpp"

#include <cstdint>
#include <vector>

namespace {

using mhf::host::GamepadState;
using mhf::host::SeatMap;

GamepadState south() {
    GamepadState s;
    s.south = true;
    return s;
}

GamepadState start() {
    GamepadState s;
    s.start = true;
    return s;
}

GamepadState east() {
    GamepadState s;
    s.east = true;
    return s;
}

void pure_seat_map() {
    SeatMap map(3);
    MHF_CHECK(map.seats() == 3);
    MHF_CHECK(map.taken_count() == 0);

    // Present but not pressing: nobody joins.
    auto c = map.update({{11, true, false}, {22, true, false}});
    MHF_CHECK(!c.any());
    MHF_CHECK(!map.taken(0));

    // Seats are taken in the order of the presses.
    c = map.update({{11, true, false}, {22, true, true}});
    MHF_CHECK(c.joined == 1u);
    MHF_CHECK(map.pad(0) == 22);
    c = map.update({{11, true, true}, {22, true, true}});
    MHF_CHECK(c.joined == 2u);
    MHF_CHECK(map.pad(1) == 11);
    MHF_CHECK(map.seat_of(11) == 1 && map.seat_of(22) == 0 && map.seat_of(33) == -1);

    // A button already held when a controller appears does not join; pressing it again does.
    c = map.update({{11, true, false}, {22, true, false}, {33, true, true}});
    MHF_CHECK(!c.any());
    c = map.update({{11, true, false}, {22, true, false}, {33, true, true}});
    MHF_CHECK(!c.any());
    c = map.update({{11, true, false}, {22, true, false}, {33, true, false}});
    c = map.update({{11, true, false}, {22, true, false}, {33, true, true}});
    MHF_CHECK(c.joined == 4u && map.pad(2) == 33);

    // Every seat is played: a fourth controller does not join.
    c = map.update({{11, true, false}, {22, true, false}, {33, true, false}, {44, true, true}});
    MHF_CHECK(!c.any());
    MHF_CHECK(map.seat_of(44) == -1);

    // A controller that goes keeps its seat, disconnected; listed but not connected is gone as well.
    c = map.update({{11, true, false}, {33, true, false}, {44, true, false}});
    MHF_CHECK(c.lost == 1u);
    MHF_CHECK(map.disconnected(0) && map.pad(0) == 22 && map.taken_count() == 3);
    c = map.update({{11, false, false}, {33, true, false}, {44, true, false}});
    MHF_CHECK(c.lost == 2u && map.disconnected(1));
    c = map.update({{11, false, false}, {33, true, false}, {44, true, false}});
    MHF_CHECK(!c.any()); // reported once

    // The same id comes back: same seat, without pressing anything.
    c = map.update({{11, true, false}, {33, true, false}, {44, true, false}});
    MHF_CHECK(c.back == 2u && !map.disconnected(1) && map.pad(1) == 11);

    // A new controller (an SDL controller plugged in again gets a new id) takes the seat whose controller is gone.
    c = map.update({{11, true, false}, {33, true, false}, {44, true, true}});
    MHF_CHECK(c.joined == 1u && map.pad(0) == 44 && !map.disconnected(0));
    // The old id coming back then has no seat and joins like anyone else (none free now).
    c = map.update({{11, true, false}, {22, true, true}, {33, true, false}, {44, true, false}});
    MHF_CHECK(!c.any() && map.seat_of(22) == -1);

    // Seats whose controller is gone are taken before free ones.
    map.release(2);
    MHF_CHECK(!map.taken(2) && map.taken_count() == 2);
    c = map.update({{11, false, false}, {22, true, false}, {44, true, false}});
    MHF_CHECK(c.lost == 2u);
    c = map.update({{11, false, false}, {22, true, true}, {44, true, false}});
    MHF_CHECK(c.joined == 2u && map.pad(1) == 22 && !map.taken(2));

    // assign: a controller has one seat at most; 0 frees.
    map.assign(2, 22);
    MHF_CHECK(map.pad(2) == 22 && !map.taken(1));
    map.assign(5, 99); // no such seat
    MHF_CHECK(map.seat_of(99) == -1);
    map.assign(2, 0);
    MHF_CHECK(!map.taken(2));

    // Out-of-range seat counts are clamped.
    MHF_CHECK(SeatMap(0).seats() == 1);
    MHF_CHECK(SeatMap(9).seats() == mhf::host::kMaxSeats);
}

// With profiles (a console's users): a seat whose controller is gone is kept for its player. A stranger takes a free
// seat, or none; the same profile with a new controller takes it back, before any free seat.
void profiles_keep_seats() {
    SeatMap map(3);
    auto c = map.update({{1, true, false, "user-a"}, {2, true, false, "user-b"}});
    c = map.update({{1, true, true, "user-a"}, {2, true, true, "user-b"}});
    MHF_CHECK(c.joined == 3u && map.pad(0) == 1 && map.pad(1) == 2);

    // Alex's controller goes. Chris (new) presses: the free seat 2, not Alex's.
    c = map.update({{2, true, false, "user-b"}, {3, true, false, "user-c"}});
    MHF_CHECK(c.lost == 1u && map.disconnected(0));
    MHF_CHECK(map.join_seat("user-c") == 2 && map.join_seat("user-a") == 0 && map.join_seat("") == 2);
    c = map.update({{2, true, false, "user-b"}, {3, true, true, "user-c"}});
    MHF_CHECK(c.joined == 4u && map.pad(2) == 3 && map.pad(0) == 1 && map.disconnected(0));

    // No free seat left: a stranger (with or without a profile) joins nowhere; Alex's seat stays Alex's.
    c = map.update({{2, true, false, "user-b"}, {3, true, false, "user-c"}, {4, true, false, "user-d"}, {5, true, false}});
    MHF_CHECK(map.join_seat("user-d") == -1 && map.join_seat("") == -1);
    c = map.update({{2, true, false, "user-b"}, {3, true, false, "user-c"}, {4, true, true, "user-d"}, {5, true, true}});
    MHF_CHECK(!c.any() && map.pad(0) == 1 && map.seat_of(4) == -1 && map.seat_of(5) == -1);

    // Alex with another controller (a new id, the same profile) presses: Alex's seat again.
    c = map.update({{2, true, false, "user-b"}, {3, true, false, "user-c"}, {6, true, false, "user-a"}});
    c = map.update({{2, true, false, "user-b"}, {3, true, false, "user-c"}, {6, true, true, "user-a"}});
    MHF_CHECK(c.joined == 1u && map.pad(0) == 6 && !map.disconnected(0));

    // The same profile goes back to its own seat even while a free seat is there, and before it.
    map.release(2);
    c = map.update({{2, false, false, "user-b"}, {6, true, false, "user-a"}, {7, true, false, "user-b"}});
    MHF_CHECK(c.lost == 2u);
    MHF_CHECK(map.join_seat("user-b") == 1 && map.join_seat("user-x") == 2);
    c = map.update({{2, false, false, "user-b"}, {6, true, false, "user-a"}, {7, true, true, "user-b"}});
    MHF_CHECK(c.joined == 2u && map.pad(1) == 7 && !map.taken(2));

    // A seat given without a profile (the program's first controller) learns it from the host's list, then is kept.
    SeatMap first(2);
    first.assign(0, 10);
    c = first.update({{10, true, false, "user-a"}, {11, true, false, "user-b"}});
    c = first.update({{11, true, false, "user-b"}});
    MHF_CHECK(c.lost == 1u && first.join_seat("user-b") == 1);
    c = first.update({{11, true, true, "user-b"}});
    MHF_CHECK(c.joined == 2u && first.pad(0) == 10 && first.pad(1) == 11);

    // A seat whose controller had no profile is anybody's, a profile's too (today's rule, desktop controllers).
    SeatMap mixed(2);
    c = mixed.update({{20, true, false}});
    c = mixed.update({{20, true, true}});
    MHF_CHECK(c.joined == 1u);
    c = mixed.update({{21, true, false, "user-a"}});
    MHF_CHECK(c.lost == 1u && mixed.join_seat("user-a") == 0);
    c = mixed.update({{21, true, true, "user-a"}});
    MHF_CHECK(c.joined == 1u && mixed.pad(0) == 21);
}

void default_host_seats() {
    // A host that knows nothing of seats (the defaults in host.hpp) is one player at seat 0.
    struct OneSeat final : mhf::host::Host {
        GamepadState pad = south();
        mhf::host::PadBindings bindings;
        bool open(const mhf::host::HostOptions &) override { return true; }
        void set_keymap(const mhf::host::KeyBindings &) override {}
        void set_padmap(const mhf::host::PadBindings &b) override { bindings = b; }
        bool poll() override { return true; }
        void present(const std::uint32_t *, int, int, int) override {}
        [[nodiscard]] GamepadState input() const override { return pad; }
        [[nodiscard]] WindowRect window_rect() const override { return {}; }
        void window_pixel_size(int &w, int &h) const override { w = h = 0; }
        void queue_audio(const std::int16_t *, std::size_t) override {}
        [[nodiscard]] std::size_t queued_audio_frames() const override { return 0; }
    } one;
    mhf::host::Host &host = one;
    MHF_CHECK(host.gamepad_count() == 0);
    MHF_CHECK(host.gamepad(0).id == 0);
    MHF_CHECK(host.seat_input(0).south);
    MHF_CHECK(!host.seat_input(1).south);
    mhf::host::PadBindings swapped;
    swapped.south = "east";
    host.set_seat_padmap(1, swapped);
    MHF_CHECK(one.bindings.south == "south");
    host.set_seat_padmap(0, swapped);
    MHF_CHECK(one.bindings.south == "east");
    MHF_CHECK(host.take_seat_captured(1).empty());

    // sync_seats on it: no controllers, nobody joins, nothing changes.
    SeatMap map(2);
    MHF_CHECK(!mhf::host::sync_seats(host, map).any());
    MHF_CHECK(host.seat_input(0).south);
}

void fake_host_hot_plug() {
    mhf::test::FakeHost host;
    SeatMap map(2);
    host.plug(101);
    host.plug(102);

    // Nobody has joined: seat 0 is everyone, as with one player.
    MHF_CHECK(!mhf::host::sync_seats(host, map).any());
    host.press(102, east());
    MHF_CHECK(host.seat_input(0).east);
    MHF_CHECK(!host.seat_input(1).east);
    host.press(102, {});
    host.capture(0, {false, "KeyK"});
    host.capture(102, {true, "north"});
    MHF_CHECK(host.take_seat_captured(0).size() == 2);

    // 102 presses Start: seat 0; 101 presses south: seat 1. Each seat reads only its controller.
    host.press(102, start());
    auto c = mhf::host::sync_seats(host, map);
    MHF_CHECK(c.joined == 1u && host.seat_pad(0) == 102 && host.seat_pad(1) == 0);
    host.press(102, {});
    host.press(101, south());
    c = mhf::host::sync_seats(host, map);
    MHF_CHECK(c.joined == 2u && host.seat_pad(1) == 101);
    MHF_CHECK(!host.seat_input(0).south && host.seat_input(1).south);
    // The keyboard belongs to seat 0.
    host.press_key(east());
    MHF_CHECK(host.seat_input(0).east && !host.seat_input(1).east);
    host.press_key({});
    // A seated controller pressing south does not join again.
    c = mhf::host::sync_seats(host, map);
    MHF_CHECK(!c.any());

    // Captured buttons go to the seat of their controller; the keyboard's to seat 0; a seatless controller's are dropped.
    host.plug(103);
    host.capture(101, {true, "west"});
    host.capture(0, {false, "KeyJ"});
    host.capture(103, {true, "east"});
    host.capture(102, {true, "north"});
    auto one = host.take_seat_captured(1);
    MHF_CHECK(one.size() == 1 && one[0].name == "west");
    auto zero = host.take_seat_captured(0);
    MHF_CHECK(zero.size() == 2 && zero[0].name == "KeyJ" && zero[1].name == "north");
    MHF_CHECK(host.take_captured().empty());

    // Each seat keeps its own bindings.
    mhf::host::PadBindings swapped;
    swapped.south = "east";
    host.set_seat_padmap(1, swapped);
    MHF_CHECK(host.seat_padmap(1).south == "east" && host.seat_padmap(0).south == "south");

    // 101 is unplugged: seat 1 reads idle and shows disconnected; seat 0 plays on.
    host.unplug(101);
    c = mhf::host::sync_seats(host, map);
    MHF_CHECK(c.lost == 2u && map.disconnected(1));
    MHF_CHECK(host.seat_pad(1) == 101); // still its seat, nothing to read
    MHF_CHECK(!host.seat_input(1).south);
    host.press(102, east());
    MHF_CHECK(host.seat_input(0).east);
    host.press(102, {});

    // 101 comes back: seat 1 again.
    host.plug(101);
    host.press(101, south());
    c = mhf::host::sync_seats(host, map);
    MHF_CHECK(c.back == 2u && !map.disconnected(1) && host.seat_input(1).south);

    // Both go, then 103 (unseated, a new id) presses south: it takes seat 0, the first whose controller is gone.
    host.unplug(101);
    host.unplug(102);
    c = mhf::host::sync_seats(host, map);
    MHF_CHECK(c.lost == 3u);
    host.press(103, south());
    c = mhf::host::sync_seats(host, map);
    MHF_CHECK(c.joined == 1u && host.seat_pad(0) == 103 && host.seat_input(0).south);
    MHF_CHECK(map.disconnected(1) && host.seat_pad(1) == 101);

    // Dropping every player returns the host to one seat reading everything.
    map.release(0);
    map.release(1);
    mhf::host::sync_seats(host, map);
    MHF_CHECK(host.seat_pad(0) == 0 && host.seat_pad(1) == 0);
    MHF_CHECK(host.seat_input(0).south);
}

} // namespace

int main() {
    pure_seat_map();
    profiles_keep_seats();
    default_host_seats();
    fake_host_hot_plug();
    return mhf::test::finish("test_seat_map");
}
