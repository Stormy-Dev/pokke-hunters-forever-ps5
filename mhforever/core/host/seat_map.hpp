#pragma once

// Which controller plays which seat in split screen (host.hpp, kMaxSeats). A controller without a seat joins by pressing
// south or Start (Cross or Options on a PlayStation pad). A seat whose controller is gone keeps it, reads idle and is
// shown as disconnected (the game never pauses: the other players' consoles go on); when the same id comes back it plays
// that seat again. Who else may take such a seat depends on whether the host knows who holds a controller
// (GamepadInfo::profile, a console's user):
// - a seat whose controller had a profile is kept for that profile: only a controller of the same profile (the same
//   user with a new controller) takes it, before any free seat; a stranger never takes over another player's game;
// - a seat whose controller had none (a desktop's controller, which gets a new id when it is plugged in again) is taken
//   by the next controller that presses, before any free seat.
// Every other controller takes the first free seat. Pure: the host is only read and told the result, by sync_seats().

#include "host/host.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mhf::host {

class SeatMap {
public:
    // `seats`: how many players may join (1..kMaxSeats).
    explicit SeatMap(int seats = kMaxSeats);

    // One controller as the host lists it, and whether it presses the join button now.
    struct Pad {
        std::uint64_t id{};
        bool connected{};
        bool join{};
        std::string profile{}; // GamepadInfo::profile: who holds it, "" when the host does not know
    };
    // What one update changed, one bit per seat.
    struct Changes {
        unsigned joined{}, lost{}, back{};
        [[nodiscard]] bool any() const { return (joined | lost | back) != 0; }
    };
    // The controllers present now (a controller missing from `pads` is gone). A join counts when the button goes down,
    // so a button already held when a controller appears, or when its seat is released, does not take a seat.
    Changes update(const std::vector<Pad> &pads);

    // Gives a seat a controller (--pads, a remembered choice) of `profile` ("": not known yet, an update learns it from
    // the host's list); 0 frees the seat. A controller has at most one seat: it leaves the seat it had. The seat counts
    // as connected until an update says otherwise.
    void assign(int seat, std::uint64_t id, std::string profile = {});
    void release(int seat) { assign(seat, 0); }
    // The seat a controller of `profile` without a seat would take if it pressed now, leaving out the seats in `skip`
    // (one bit per seat); -1 when none.
    [[nodiscard]] int join_seat(const std::string &profile, unsigned skip = 0) const;

    [[nodiscard]] int seats() const { return seats_; }
    [[nodiscard]] std::uint64_t pad(int seat) const;
    // Whether the seat has a controller, connected or not.
    [[nodiscard]] bool taken(int seat) const { return pad(seat) != 0; }
    // A seat that has a controller which is gone.
    [[nodiscard]] bool disconnected(int seat) const;
    [[nodiscard]] int taken_count() const;
    // The seat of a controller, or -1.
    [[nodiscard]] int seat_of(std::uint64_t id) const;

private:
    struct Seat {
        std::uint64_t pad{};
        bool connected{};
        std::string profile{}; // of its controller
    };
    int seats_;
    std::array<Seat, kMaxSeats> seat_{};
    std::vector<std::uint64_t> held_; // controllers whose join button was down at the last update
    std::vector<std::uint64_t> seen_; // the controllers of the last update
};

// The join button: south or Start.
[[nodiscard]] inline bool join_pressed(const GamepadState &s) { return s.south || s.start; }

// A controller as the host lists it now, by id; only the id when it is not listed (gone, or never listed).
[[nodiscard]] GamepadInfo gamepad_info(const Host &host, std::uint64_t id);

// One step on the host's main thread: reads the host's controllers, updates `map` and gives every seat its controller
// (Host::set_seat; a free seat gets none). Returns what changed.
SeatMap::Changes sync_seats(Host &host, SeatMap &map);

} // namespace mhf::host
