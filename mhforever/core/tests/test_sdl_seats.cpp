// The desktop host's seats over SDL's virtual controllers (no real controller, no game data): with no seat given, seat 0
// reads every controller as before; with seats, each reads its own, and a controller that goes and comes back with a new
// id takes its seat again through SeatMap.

#include "host/sdl_host.hpp"
#include "host/seat_map.hpp"

#include "check.hpp"

#include <SDL3/SDL.h>

#include <cstdint>
#include <cstdio>

namespace {

SDL_JoystickID attach(const char *name) {
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.name = name;
    return SDL_AttachVirtualJoystick(&desc);
}

struct Virtual {
    SDL_JoystickID id{};
    SDL_Joystick *joystick{};
    void attach_as(const char *name) {
        id = attach(name);
        joystick = SDL_OpenJoystick(id);
    }
    void detach() {
        if (joystick != nullptr) SDL_CloseJoystick(joystick);
        SDL_DetachVirtualJoystick(id);
        joystick = nullptr;
    }
    void button(SDL_GamepadButton b, bool down) const { SDL_SetJoystickVirtualButton(joystick, b, down); }
};

} // namespace

int main() {
    using namespace mhf::host;
    // The hidden window never has the focus, and SDL ignores controllers without it unless told otherwise.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SdlHost host;
    HostOptions options;
    options.hidden = true;
    if (!host.open(options)) {
        std::printf("test_sdl_seats: no SDL video, skipped\n");
        return 0;
    }
    Host &h = host;
    Virtual a, b;
    a.attach_as("Virtual A");
    b.attach_as("Virtual B");
    MHF_CHECK(a.id != 0 && b.id != 0 && a.joystick != nullptr && b.joystick != nullptr);
    h.poll(); // GAMEPAD_ADDED for both
    MHF_CHECK(h.gamepad_count() == 2);
    const GamepadInfo first = h.gamepad(0);
    MHF_CHECK(first.connected && (first.id == a.id || first.id == b.id));
    MHF_CHECK(h.gamepad(2).id == 0);

    // No seats: seat 0 is input(), every controller; seat 1 idle.
    b.button(SDL_GAMEPAD_BUTTON_EAST, true);
    h.poll();
    MHF_CHECK(h.input().east && h.seat_input(0).east && !h.seat_input(1).east);
    MHF_CHECK(h.gamepad_input(b.id).east && !h.gamepad_input(a.id).east);
    b.button(SDL_GAMEPAD_BUTTON_EAST, false);
    h.poll();

    // Joining: B presses Start (seat 0), A presses south (seat 1).
    SeatMap map(2);
    sync_seats(h, map);
    b.button(SDL_GAMEPAD_BUTTON_START, true);
    h.poll();
    MHF_CHECK(sync_seats(h, map).joined == 1u);
    b.button(SDL_GAMEPAD_BUTTON_START, false);
    a.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    h.poll();
    MHF_CHECK(sync_seats(h, map).joined == 2u);
    MHF_CHECK(map.pad(0) == b.id && map.pad(1) == a.id);
    MHF_CHECK(h.seat_input(1).south && !h.seat_input(0).south);
    MHF_CHECK(h.input().south); // input() stays every controller
    a.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
    h.poll();

    // Seat bindings are the seat's own.
    PadBindings swapped;
    swapped.east = "south";
    h.set_seat_padmap(1, swapped);
    a.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    h.poll();
    MHF_CHECK(h.seat_input(1).east && h.seat_input(1).south);
    MHF_CHECK(!h.seat_input(0).east);
    a.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
    h.poll();

    // Captured buttons go to their controller's seat.
    h.set_capture(true);
    a.button(SDL_GAMEPAD_BUTTON_NORTH, true);
    b.button(SDL_GAMEPAD_BUTTON_WEST, true);
    h.poll();
    const auto one = h.take_seat_captured(1);
    MHF_CHECK(one.size() == 1 && one[0].pad && one[0].name == "north");
    const auto zero = h.take_seat_captured(0);
    MHF_CHECK(zero.size() == 1 && zero[0].name == "west");
    h.set_capture(false);
    a.button(SDL_GAMEPAD_BUTTON_NORTH, false);
    b.button(SDL_GAMEPAD_BUTTON_WEST, false);
    h.poll();

    // A goes: seat 1 idle and disconnected. It comes back with a new id and takes seat 1 again with south.
    a.detach();
    h.poll();
    MHF_CHECK(h.gamepad_count() == 1);
    MHF_CHECK(sync_seats(h, map).lost == 2u && map.disconnected(1));
    MHF_CHECK(!h.seat_input(1).south);
    a.attach_as("Virtual A");
    h.poll();
    sync_seats(h, map);
    a.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    h.poll();
    MHF_CHECK(sync_seats(h, map).joined == 2u && map.pad(1) == a.id && !map.disconnected(1));
    MHF_CHECK(h.seat_input(1).south);

    // Every seat released: back to one seat reading everything.
    map.release(0);
    map.release(1);
    sync_seats(h, map);
    MHF_CHECK(h.seat_input(0).south);

    a.detach();
    b.detach();
    return mhf::test::finish("test_sdl_seats");
}
