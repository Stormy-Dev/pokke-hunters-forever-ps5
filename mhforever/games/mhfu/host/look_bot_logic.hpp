#pragma once

// How a player looks around, for the test autopilot (look_bot.hpp, MHF_LOOK): the right stick over time, swing after swing
// with pauses in between. Pure logic, no game. The stick eases in and out and is never thrown over, the length, speed and
// direction change, now and then it also looks up or down, and often a small push back ends a swing that went too far.
//
// The same seed and player give the same swings: each is drawn from its own number, and time is the game's (logic frames),
// counted only while the camera takes the stick. Every part of the game (the village, a quest) starts them from the first.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mhf::mhfu::look {

// One swing of the stick. Times in seconds, pushes as the stick's axes (-1..1, right and down positive).
struct Swing {
    double pause = 1.0;                  // before it
    double length = 0.0;                 // of the main push
    float x = 0.0f, y = 0.0f;            // how far the stick is pushed at most
    double ease_in = 0.0, ease_out = 0.0;
    double back_after = 0.0, back_length = 0.0; // the push back at the end, 0 long: none
    float back_x = 0.0f;
    [[nodiscard]] double whole() const { return back_length > 0.0 ? length + back_after + back_length : length; }
};

struct Push {
    float x = 0.0f, y = 0.0f;
};

[[nodiscard]] inline double smooth(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// The stick `t` seconds into the swing.
[[nodiscard]] inline Push push_at(const Swing &s, double t) {
    if (t <= 0.0 || t >= s.whole()) return {};
    if (t < s.length) {
        const double eased = smooth(t / s.ease_in) * smooth((s.length - t) / s.ease_out);
        const double hand = 1.0 - 0.04 * (1.0 + std::sin(t * 7.0)); // no thumb holds a stick quite still
        return {static_cast<float>(s.x * eased * hand), static_cast<float>(s.y * eased * hand)};
    }
    const double back = t - s.length - s.back_after;
    if (back <= 0.0) return {};
    const double half = s.back_length / 2.0;
    return {static_cast<float>(s.back_x * smooth(back / half) * smooth((s.back_length - back) / half)), 0.0f};
}

// The swing with this number (from 0) of a player in a part of the game.
[[nodiscard]] inline Swing swing(std::uint64_t seed, int player, int part, std::uint32_t number) {
    std::uint64_t state = seed * 0x9E3779B97F4A7C15ull + static_cast<std::uint64_t>(player) * 0xD1B54A32D192ED03ull +
                          static_cast<std::uint64_t>(part) * 0x8CB92BA72F3D8DD7ull + number * 0xABC98388FB8FAC03ull;
    const auto between = [&](double least, double most) { // splitmix64
        state += 0x9E3779B97F4A7C15ull;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return least + (most - least) * (static_cast<double>((z ^ (z >> 31)) >> 11) / 9007199254740992.0);
    };
    Swing s;
    s.pause = between(1.0, 5.0);
    const double kind = between(0.0, 1.0);
    double far = 0.0;
    if (kind < 0.35) s.length = between(0.3, 0.8), far = between(0.4, 0.85);      // a glance aside
    else if (kind < 0.7) s.length = between(1.0, 2.5), far = between(0.35, 0.6);  // a slow pan
    else s.length = between(1.1, 1.7), far = between(0.9, 1.0);                   // turning round
    const bool left = between(0.0, 1.0) < 0.5;
    s.x = static_cast<float>(left ? -far : far);
    if (between(0.0, 1.0) < 0.45) { // up and down by turns, so that the view does not end at the sky or the ground
        s.y = static_cast<float>(between(0.22, 0.45));
        if (number % 2 == 0) s.y = -s.y;
    }
    // A long way takes the thumb longer; a short glance is all easing.
    const double ease = std::min(between(0.16, 0.3) + 0.1 * far, s.length / 2.0);
    s.ease_in = ease;
    s.ease_out = std::min(ease * between(1.0, 1.5), s.length - ease);
    if (between(0.0, 1.0) < 0.6) {
        s.back_after = between(0.05, 0.2);
        s.back_length = between(0.3, 0.45);
        s.back_x = static_cast<float>((left ? 1.0 : -1.0) * std::min(between(0.25, 0.4), 0.75 * far));
    }
    return s;
}

// One player's swings, one after another.
class LookBot {
public:
    LookBot() = default;
    LookBot(std::uint64_t seed, int player) : seed_(seed), player_(player) { next(); }

    // One frame of `seconds` of game time. `free`: the camera takes the stick (no menu, scene or loading); without it the
    // stick is let go at once, a swing is over and the time stands still. `part`: which part of the game this is.
    Push frame(double seconds, bool free, int part) {
        began_ = ended_ = false;
        if (part != part_) {
            ended_ = swinging();
            cut_ = ended_;
            part_ = part;
            number_ = 0;
            next();
        }
        if (!free) {
            if (swinging()) {
                ended_ = cut_ = true;
                ++number_;
                next();
            }
            return {};
        }
        const bool before = swinging();
        at_ += seconds;
        if (!before && swinging()) began_ = true, cut_ = false;
        if (at_ >= swing_.pause + swing_.whole()) {
            ended_ = true;
            ++number_;
            next();
            return {};
        }
        return push_at(swing_, at_ - swing_.pause);
    }

    [[nodiscard]] bool swinging() const { return at_ > swing_.pause; }
    [[nodiscard]] bool began() const { return began_; } // in the last frame
    [[nodiscard]] bool ended() const { return ended_; }
    [[nodiscard]] bool cut() const { return cut_; } // the last one ended early
    [[nodiscard]] std::uint32_t number() const { return number_; }
    [[nodiscard]] const Swing &now() const { return swing_; }

private:
    void next() {
        swing_ = swing(seed_, player_, part_, number_);
        at_ = 0.0;
    }
    std::uint64_t seed_ = 1;
    int player_ = 0, part_ = 0;
    std::uint32_t number_ = 0;
    Swing swing_;
    double at_ = 0.0;
    bool began_ = false, ended_ = false, cut_ = false;
};

} // namespace mhf::mhfu::look
