#include "host/seat_map.hpp"

#include <algorithm>
#include <utility>

namespace mhf::host {

SeatMap::SeatMap(int seats) : seats_(std::clamp(seats, 1, kMaxSeats)) {}

std::uint64_t SeatMap::pad(int seat) const {
    return seat >= 0 && seat < seats_ ? seat_[static_cast<std::size_t>(seat)].pad : 0;
}

bool SeatMap::disconnected(int seat) const {
    return taken(seat) && !seat_[static_cast<std::size_t>(seat)].connected;
}

int SeatMap::taken_count() const {
    int n = 0;
    for (int i = 0; i < seats_; ++i) n += taken(i) ? 1 : 0;
    return n;
}

int SeatMap::seat_of(std::uint64_t id) const {
    if (id == 0) return -1;
    for (int i = 0; i < seats_; ++i) {
        if (seat_[static_cast<std::size_t>(i)].pad == id) return i;
    }
    return -1;
}

void SeatMap::assign(int seat, std::uint64_t id, std::string profile) {
    if (seat < 0 || seat >= seats_) return;
    if (id != 0) {
        const int had = seat_of(id);
        if (had >= 0) seat_[static_cast<std::size_t>(had)] = {};
    }
    seat_[static_cast<std::size_t>(seat)] = {id, id != 0, id != 0 ? std::move(profile) : std::string()};
}

int SeatMap::join_seat(const std::string &profile, unsigned skip) const {
    const auto open = [skip](int i) { return (skip & (1u << i)) == 0; };
    // The seat this profile's controller left; a seat whose controller had no profile; a free seat.
    if (!profile.empty()) {
        for (int i = 0; i < seats_; ++i) {
            if (open(i) && disconnected(i) && seat_[static_cast<std::size_t>(i)].profile == profile) return i;
        }
    }
    for (int i = 0; i < seats_; ++i) {
        if (open(i) && disconnected(i) && seat_[static_cast<std::size_t>(i)].profile.empty()) return i;
    }
    for (int i = 0; i < seats_; ++i) {
        if (open(i) && !taken(i)) return i;
    }
    return -1;
}

SeatMap::Changes SeatMap::update(const std::vector<Pad> &pads) {
    Changes changes;
    const auto find = [&pads](std::uint64_t id) -> const Pad * {
        for (const Pad &p : pads) {
            if (p.id == id) return &p;
        }
        return nullptr;
    };
    // Seats whose controller went or came back.
    for (int i = 0; i < seats_; ++i) {
        Seat &s = seat_[static_cast<std::size_t>(i)];
        if (s.pad == 0) continue;
        const Pad *p = find(s.pad);
        const bool connected = p != nullptr && p->connected;
        if (p != nullptr && s.profile.empty()) s.profile = p->profile; // assigned before the host listed it
        if (s.connected && !connected) changes.lost |= 1u << i;
        if (!s.connected && connected) changes.back |= 1u << i;
        s.connected = connected;
    }
    // Controllers without a seat: a join press takes the seat join_seat() names.
    std::vector<std::uint64_t> held;
    for (const Pad &p : pads) {
        if (p.id == 0 || !p.connected || !p.join) continue;
        held.push_back(p.id);
        if (seat_of(p.id) >= 0) continue;
        const bool known = std::find(seen_.begin(), seen_.end(), p.id) != seen_.end();
        if (!known || std::find(held_.begin(), held_.end(), p.id) != held_.end()) continue; // not pressed just now
        const int seat = join_seat(p.profile);
        if (seat < 0) continue; // every seat is played, or kept for the players whose controller is gone
        seat_[static_cast<std::size_t>(seat)] = {p.id, true, p.profile};
        changes.joined |= 1u << seat;
    }
    held_.swap(held);
    seen_.clear();
    for (const Pad &p : pads) seen_.push_back(p.id);
    return changes;
}

GamepadInfo gamepad_info(const Host &host, std::uint64_t id) {
    for (int i = 0; i < host.gamepad_count(); ++i) {
        GamepadInfo info = host.gamepad(i);
        if (info.id == id) return info;
    }
    GamepadInfo info;
    info.id = id;
    return info;
}

SeatMap::Changes sync_seats(Host &host, SeatMap &map) {
    std::vector<SeatMap::Pad> pads;
    const int count = host.gamepad_count();
    pads.reserve(static_cast<std::size_t>(std::max(count, 0)));
    for (int i = 0; i < count; ++i) {
        const GamepadInfo info = host.gamepad(i);
        if (info.id == 0) continue;
        const bool join = info.connected && join_pressed(host.gamepad_input(info.id));
        pads.push_back({info.id, info.connected, join, info.profile});
    }
    const SeatMap::Changes changes = map.update(pads);
    for (int seat = 0; seat < map.seats(); ++seat) host.set_seat(seat, map.pad(seat));
    return changes;
}

} // namespace mhf::host
