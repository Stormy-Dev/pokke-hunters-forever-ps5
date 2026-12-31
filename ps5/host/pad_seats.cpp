// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad_seats.hpp"

#include <algorithm>
#include <cstdio>

namespace mhf::ps5 {

PadSeats::~PadSeats() {
    for (Pad &p : pads_) {
        if (p.handle >= 0 && p.running) device_.motors(p.handle, 0, 0);
        if (p.handle >= 0 && p.light >= 0) device_.light(p.handle, -1);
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
            if (p.light >= 0) device_.light(p.handle, p.light);
            // Connected from the start: a controller that opens is there, even before its first sample is read.
            p.sample = PadSample{};
            p.sample.connected = true;
            PadSample s;
            if (device_.read(p.handle, s) == 1) p.sample = s;
            continue;
        }
        if (p.running && now >= p.quiet_at) {
            p.running = false;
            device_.motors(p.handle, 0, 0);
        }
        PadSample s;
        const int r = device_.read(p.handle, s);
        if (r == 1) {
            p.sample = s;
        } else if (r < 0) { // spent: the device closed it; try again later
            std::fprintf(stderr, "[ps5host] user %d controller gone\n", p.user);
            p.handle = -1;
            p.running = false;
            p.sample = PadSample{};
            p.next_try = now + std::chrono::seconds(1);
        }
    }
}

void PadSeats::rumble(std::uint64_t id, float low, float high, int ms, Clock::time_point now) {
    const auto level = [](float v) { return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
    for (Pad &p : pads_) {
        if (p.user < 0 || id_of(p.user) != id || p.handle < 0 || ms <= 0) continue;
        device_.motors(p.handle, level(low), level(high));
        p.running = true;
        p.quiet_at = now + std::chrono::milliseconds(ms);
    }
}

void PadSeats::light(std::uint64_t id, int rgb) {
    for (Pad &p : pads_) {
        if (p.user < 0 || id_of(p.user) != id || p.light == rgb) continue;
        p.light = rgb;
        if (p.handle >= 0) device_.light(p.handle, rgb);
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
