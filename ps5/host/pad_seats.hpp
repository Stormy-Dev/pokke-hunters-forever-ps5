// SPDX-License-Identifier: GPL-3.0-or-later
// One controller per logged-in PS5 user (split screen: a player is a user or a guest with a controller). The system
// calls are behind PadDevice so that this logic runs in tests; ps5_host.cpp gives it the console's (shell/pad.c).
// Users are looked up again every 2 s (a player who logs in later); a controller that cannot be opened yet is tried
// again every second; a spent handle (controller off) is closed and the user's pad shows as disconnected until it
// opens again. A controller's id is its user's id, stable while the user stays logged in.
#pragma once

#include "pad_map.hpp"

#include "host/host.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <string>

namespace mhf::ps5 {

class PadDevice {
public:
    virtual ~PadDevice() = default;
    // The logged-in users, -1 for an empty place; false when the system could not tell.
    virtual bool users(std::array<std::int32_t, 4> &out) = 0;
    virtual std::string name(std::int32_t user) = 0;
    virtual std::int32_t open(std::int32_t user) = 0;              // a handle, or <0
    virtual int read(std::int32_t handle, PadSample &sample) = 0;   // 1 new sample, 0 none, <0 spent (closed)
    virtual void close(std::int32_t handle) = 0;
    virtual void motors(std::int32_t handle, std::uint8_t heavy, std::uint8_t light) = 0; // until the next call
    virtual void light(std::int32_t handle, int rgb) = 0; // 0xRRGGBB, or -1 for the console's own; until the next call
};

class PadSeats {
public:
    using Clock = std::chrono::steady_clock;
    PadSeats(PadDevice &device, std::int32_t initial_user) : device_(device), initial_(initial_user) {}
    ~PadSeats();
    PadSeats(const PadSeats &) = delete;
    PadSeats &operator=(const PadSeats &) = delete;

    // Reads every open controller; looks for users and opens controllers when it is time.
    void poll(Clock::time_point now);

    // Runs a controller's motors (0..1 each) for `ms`; poll() stops them. In place of what they still do.
    void rumble(std::uint64_t id, float low, float high, int ms, Clock::time_point now);
    // The colour of a controller's light (PadDevice::light), also once it opens again; given back at the end.
    void light(std::uint64_t id, int rgb);

    [[nodiscard]] int count() const;                       // users known (logged in)
    [[nodiscard]] host::GamepadInfo info(int index) const; // id = user id + 1 (0 means none), profile "user-<id>"
    // The newest sample of a controller (idle when unknown or disconnected).
    [[nodiscard]] PadSample sample(std::uint64_t id) const;
    // The initial user's controller (the one-player pad, as before split screen).
    [[nodiscard]] PadSample initial() const { return sample(id_of(initial_)); }
    [[nodiscard]] std::uint64_t initial_id() const { return id_of(initial_); }
    [[nodiscard]] static std::uint64_t id_of(std::int32_t user) {
        return user < 0 ? 0 : static_cast<std::uint64_t>(user) + 1u;
    }

private:
    struct Pad {
        std::int32_t user = -1;
        std::int32_t handle = -1;
        std::string name;
        PadSample sample;
        Clock::time_point next_try{};
        bool running = false; // the motors, until `quiet_at`
        Clock::time_point quiet_at{};
        int light = -1;
    };
    void scan();
    PadDevice &device_;
    std::int32_t initial_;
    std::array<Pad, 4> pads_{};
    Clock::time_point next_scan_{};
};

} // namespace mhf::ps5
