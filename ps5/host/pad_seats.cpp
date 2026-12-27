// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad_seats.hpp"

#include <cstdio>

namespace mhf::ps5 {

PadSeats::~PadSeats() {
    for (Pad &p : pads_) {
        if (p.handle >= 0) device_.close(p.handle);
    }
}

void PadSeats::scan() {
    std::array<std::int32_t, 4> users{-1, -1, -1, -1};
    if (!device_.users(users)) return;
    // Users who left: their place is freed.
    for (Pad &p : pads_) {
        if (p.user < 0) continue;
        bool still = false;
        for (std::int32_t u : users) still |= u == p.user;
        if (still) continue;
        std::fprintf(stderr, "[ps5host] user %d logged out\n", p.user);
        if (p.handle >= 0) device_.close(p.handle);
        p = Pad{};
    }
    // New users take a free place.
    for (std::int32_t u : users) {
        if (u < 0) continue;
        bool known = false;
        for (const Pad &p : pads_) known |= p.user == u;
        if (known) continue;
        for (Pad &p : pads_) {
            if (p.user >= 0) continue;
            p = Pad{};
            p.user = u;
            p.name = device_.name(u);
            std::fprintf(stderr, "[ps5host] user %d logged in\n", u);
            break;
        }
    }
}

void PadSeats::poll(Clock::time_point now) {
    if (now >= next_scan_) {
        next_scan_ = now + std::chrono::seconds(2);
        scan();
    }
    for (Pad &p : pads_) {
        if (p.user < 0) continue;
        if (p.handle < 0) {
            if (now < p.next_try) continue;
            p.next_try = now + std::chrono::seconds(1);
            p.handle = device_.open(p.user);
            if (p.handle < 0) continue;
            std::fprintf(stderr, "[ps5host] user %d controller open\n", p.user);
            // Connected from the start: a controller that opens is there, even before its first sample is read.
            p.sample = PadSample{};
            p.sample.connected = true;
            PadSample s;
            if (device_.read(p.handle, s) == 1) p.sample = s;
            continue;
        }
        PadSample s;
        const int r = device_.read(p.handle, s);
        if (r == 1) {
            p.sample = s;
        } else if (r < 0) { // spent: the device closed it; try again later
            std::fprintf(stderr, "[ps5host] user %d controller gone\n", p.user);
            p.handle = -1;
            p.sample = PadSample{};
            p.next_try = now + std::chrono::seconds(1);
        }
    }
}

int PadSeats::count() const {
    int n = 0;
    for (const Pad &p : pads_) n += p.user >= 0 ? 1 : 0;
    return n;
}

host::GamepadInfo PadSeats::info(int index) const {
    for (const Pad &p : pads_) {
        if (p.user < 0) continue;
        if (index-- == 0) {
            host::GamepadInfo g;
            g.id = id_of(p.user);
            g.name = p.name;
            g.connected = p.handle >= 0; // a spent handle is a controller gone (its samples' flag is not relied on)
            g.profile = "user-" + std::to_string(p.user); // the console user's own saves (stable while the account exists)
            return g;
        }
    }
    return {};
}

PadSample PadSeats::sample(std::uint64_t id) const {
    for (const Pad &p : pads_) {
        if (p.user >= 0 && id_of(p.user) == id) return p.handle >= 0 ? p.sample : PadSample{};
    }
    return {};
}

} // namespace mhf::ps5
