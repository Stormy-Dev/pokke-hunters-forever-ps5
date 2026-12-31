// The colours of a picture on an HDR10 display (vk_shaders/hdr_out.frag, which does this on the GPU): the same in C++, for the
// tests and for whoever wants to know what a value of the picture comes to.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <cstdint>
#include <cstdlib>

namespace mhf::psp::hdr {

struct Levels {
    float white = 203.0f;     // nits of the picture's white (ITU-R BT.2408's reference white)
    float brightest = 600.0f; // and of white where the picture glows most (the flames)
    float effects = 400.0f;   // and at most of the light the game's effects add (hdr_effects.hpp); 0: they do not glow
    // What the SDR picture is taken to have been shown with. A plain power curve, as TVs have, not sRGB's with its straight
    // start, which would lift the dark parts.
    float gamma = 2.2f;
};

// MHF_HDR_WHITE, MHF_HDR_FIRE and MHF_HDR_EFFECTS=<nits> change them.
[[nodiscard]] inline Levels levels_from_environment(Levels l = {}) {
    const auto nits = [](const char *name, float otherwise, bool none = false) {
        const char *v = std::getenv(name);
        if (v == nullptr || *v == 0) return otherwise;
        const double n = std::atof(v);
        return n > 0.0 ? static_cast<float>(std::min(n, 10000.0)) : none ? 0.0f : otherwise;
    };
    l.white = nits("MHF_HDR_WHITE", l.white);
    l.brightest = std::max(nits("MHF_HDR_FIRE", l.brightest), l.white);
    l.effects = std::min(nits("MHF_HDR_EFFECTS", l.effects, true), l.brightest);
    return l;
}

// What the menu's HDR page changes while the game runs. One for the program: it has one window, on one display, which split
// screen's players share. The menu writes, the window's last pass and the effects read.
enum Pattern { kNoPattern = 0, kPeakPattern = 1, kWhitePattern = 2, kEffectsPattern = 3 };
struct Display {
    std::atomic<float> white{Levels{}.white}, brightest{Levels{}.brightest}, effects{Levels{}.effects};
    std::atomic<int> pattern{kNoPattern}; // the test picture in the window's lower half
    std::atomic<bool> wanted{false};      // HDR from the next start on (this start's is --hdr)
    std::atomic<bool> offered{false};     // the display takes HDR10 (set where the window's format is chosen)
    std::atomic<bool> active{false};      // and the window is shown so
    std::atomic<bool> adjusted{true};     // the menu's HDR page has been seen; until then it opens by itself (--hdr-adjust)
};
inline Display display;

inline void set_levels(float white, float brightest, float effects) {
    Levels l;
    l.white = std::clamp(white, 80.0f, 500.0f);
    l.brightest = std::clamp(brightest, std::max(l.white, 400.0f), 4000.0f);
    l.effects = std::clamp(effects, 0.0f, l.brightest);
    display.white = l.white;
    display.brightest = l.brightest;
    display.effects = l.effects;
}

// The levels to draw with now: the environment's before the menu's.
[[nodiscard]] inline Levels levels_now() {
    Levels l;
    l.white = display.white.load(std::memory_order_relaxed);
    l.brightest = display.brightest.load(std::memory_order_relaxed);
    l.effects = display.effects.load(std::memory_order_relaxed);
    return levels_from_environment(l);
}

// How much an effect glows at most, of what the flames do.
[[nodiscard]] inline float effects_share(const Levels &l) {
    return l.effects <= l.white || l.brightest <= l.white ? 0.0f : (l.effects - l.white) / (l.brightest - l.white);
}

// SMPTE ST 2084: 0 to 10000 nits as 0 to 1.
[[nodiscard]] inline double pq(double nits) {
    const double y = std::pow(std::clamp(nits, 0.0, 10000.0) / 10000.0, 2610.0 / 16384.0);
    return std::pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y), 2523.0 / 32.0);
}

[[nodiscard]] inline double pq_nits(double value) {
    const double v = std::pow(std::clamp(value, 0.0, 1.0), 32.0 / 2523.0);
    return 10000.0 * std::pow(std::max(v - 3424.0 / 4096.0, 0.0) / (2413.0 / 128.0 - 2392.0 / 128.0 * v), 16384.0 / 2610.0);
}

// Linear light, BT.709's primaries to BT.2020's (ITU-R BT.2087).
[[nodiscard]] inline std::array<double, 3> bt2020(const std::array<double, 3> &c) {
    return {0.6274039 * c[0] + 0.3292830 * c[1] + 0.0433131 * c[2], 0.0690973 * c[0] + 0.9195404 * c[1] + 0.0113623 * c[2],
            0.0163914 * c[0] + 0.0880133 * c[1] + 0.8955953 * c[2]};
}

// A colour of the picture (0 to 1 each), and how much it glows (0 to 1), as PQ values.
[[nodiscard]] inline std::array<double, 3> encode(const std::array<double, 3> &picture, double glow = 0.0, const Levels &levels = {}) {
    const double nits = std::lerp(static_cast<double>(levels.white), static_cast<double>(levels.brightest), glow);
    std::array<double, 3> c{};
    for (std::size_t i = 0; i < 3; ++i) c[i] = nits * std::pow(picture[i], static_cast<double>(levels.gamma));
    c = bt2020(c);
    for (double &v : c) v = pq(v);
    return c;
}

} // namespace mhf::psp::hdr
