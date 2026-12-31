// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The light of the player's controller as the hunter's health (docs/06-mhfu-module.md section 9): a camp fire that burns
// down with it, flares up when the hunter is hit and breathes when little is left; or jade while all is well, over amber to
// a deep red, which reddens for a moment with a hit and shimmers when they heal. Either glides to a new health, goes out as
// the hunter faints and comes back as they rise. Only the decisions, so that they run in a test; main.cpp
// reads the game.

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace mhf::mhfu {

enum class LightStyle { Off = 0, Embers = 1, Jade = 2 };

enum class LightPlace {
    Quest,  // the health counts
    Paused, // in a quest, but the hunter cannot be read now (loading): the light stays as it is
    Town,   // anywhere else
};

struct LightView {
    LightPlace place = LightPlace::Town;
    int health = 0, health_most = 0;
};

class LightLogic {
public:
    static constexpr int kSystem = -1; // the console's own colour: the player's, by which split screen tells them apart
    static constexpr int kTown = 0x8A6A48, kTownFire = 0xC8742A;

    // The colour to show from now on (0xRRGGBB or kSystem), when it is another than the last. `alone`: nobody else plays,
    // so in town the light need not say whose controller it is. `now`: seconds.
    std::optional<int> next(const LightView &view, LightStyle style, bool alone, double now) {
        const bool on = style != LightStyle::Off, fire = style == LightStyle::Embers;
        if (!on || view.place == LightPlace::Town) {
            in_quest_ = false;
            return show(!on || !alone ? kSystem : fire ? kTownFire : kTown, now, true);
        }
        if (view.place == LightPlace::Paused || view.health_most <= 0) return std::nullopt;
        const float health = std::clamp(100.0f * static_cast<float>(view.health) / static_cast<float>(view.health_most), 0.0f, 100.0f);
        if (!in_quest_) {
            if (view.health <= 0) return std::nullopt; // not in the hunter's shoes yet
            in_quest_ = true, fainted_ = false;
            shown_ = health, last_ = view.health, low_ = view.health;
            hit_at_ = heal_at_ = kNever, rose_at_ = now, window_at_ = now, before_ = now;
        }
        if (view.health <= 0 && !fainted_) fainted_ = true, fainted_at_ = now;
        if (view.health > 0 && fainted_) {
            fainted_ = false, rose_at_ = now, shown_ = health;
            hit_at_ = heal_at_ = kNever, last_ = low_ = view.health, window_at_ = now;
        }
        // Another most (a meal, the start of a quest) sets the health anew: neither a hit nor a potion.
        if (view.health_most != most_) most_ = view.health_most, last_ = low_ = view.health, window_at_ = now;
        // Poison, heat and hunger take a point or two at a time, and health comes back by the point: neither flashes. A
        // potion fills the bar over some frames, so what counts is the rise within half a second.
        if (last_ - view.health > kSmallLoss && now - hit_at_ >= kApart) hit_at_ = now;
        if (now - window_at_ > 0.5 || view.health < last_) window_at_ = now, low_ = view.health;
        if (view.health - low_ >= kPotion && now - heal_at_ >= kApart) heal_at_ = now;
        last_ = view.health;
        shown_ += (health - shown_) * static_cast<float>(1.0 - std::exp(-std::min(0.1, now - before_) * 3.5));
        before_ = now;

        Colour c = of_health(shown_, fire ? kEmbers : kJade);
        const float hit = static_cast<float>(now - hit_at_), heal = static_cast<float>(now - heal_at_);
        if (fire) {
            // Under a quarter the embers breathe, a breath in two and a half seconds, from a dark to a bright red (a
            // controller's light turns orange with little green, so there is next to none); the wave starts where it is dark.
            if (shown_ < kLittle) {
                if (breath_at_ < 0.0) breath_at_ = now;
                const float wave = 0.5f - 0.5f * std::cos(static_cast<float>(std::fmod(now - breath_at_, 2.5) / 2.5) * 6.2831853f);
                c = mix(c, {255, 6, 0}, 0.8f * wave);
            } else {
                breath_at_ = -1.0;
            }
            const float sinks = 1.0f - (hit - 0.12f) / 0.88f;
            if (hit < 1.0f) c = mix(c, {255, 227, 176}, hit < 0.12f ? hit / 0.12f : sinks * sinks);
        } else if (hit < 0.7f) c = mix(c, {255, 26, 26}, hit < 0.1f ? hit / 0.1f : 1.0f - (hit - 0.1f) / 0.6f);
        if (!fire && heal < 1.0f) c = mix(c, {184, 255, 214}, 0.75f * (heal < 0.2f ? heal / 0.2f : 1.0f - (heal - 0.2f) / 0.8f));
        const float bright = fainted_ ? 1.0f - static_cast<float>(now - fainted_at_) / 1.5f : static_cast<float>(now - rose_at_) / 1.2f;
        return show(packed(mix({0, 0, 0}, c, bright)), now, false);
    }

private:
    using Colour = std::array<float, 3>;
    using Steps = std::array<Colour, 5>; // at 100, 75, 50, 30 and 20 percent
    static constexpr Steps kEmbers{{{0xFF, 0xB3, 0x47}, {0xFF, 0x8A, 0x1F}, {0xE8, 0x56, 0x0D}, {0xD0, 0x24, 0x04}, {0x90, 0x03, 0x00}}};
    static constexpr Steps kJade{{{0x2F, 0xBF, 0x71}, {0x9C, 0xC2, 0x3A}, {0xE8, 0xA2, 0x1C}, {0xE6, 0x34, 0x0C}, {0xE0, 0x04, 0x04}}};
    static constexpr float kLittle = 25.0f;
    static constexpr double kNever = -1e9;
    static constexpr double kApart = 1.0; // no more than one flash of a kind each second
    static constexpr int kSmallLoss = 2, kPotion = 8;

    static Colour mix(const Colour &a, const Colour &b, float t) {
        t = std::clamp(t, 0.0f, 1.0f);
        return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
    }
    static int packed(const Colour &c) {
        const auto at = [&](std::size_t i) { return static_cast<int>(std::lround(std::clamp(c[i], 0.0f, 255.0f))); };
        return at(0) << 16 | at(1) << 8 | at(2);
    }
    static Colour of_health(float health, const Steps &colour) {
        constexpr std::array<float, 5> at{100, 75, 50, 30, 20};
        for (std::size_t i = 1; i < at.size(); ++i)
            if (health >= at[i]) return mix(colour[i], colour[i - 1], (health - at[i]) / (at[i - 1] - at[i]));
        return colour.back();
    }
    // A glide is told in steps of a thirtieth of a second: a controller takes no more.
    std::optional<int> show(int colour, double now, bool at_once) {
        if (colour == told_ || (!at_once && now - told_at_ < 1.0 / 30.0)) return std::nullopt;
        told_ = colour, told_at_ = now;
        return colour;
    }

    bool in_quest_ = false, fainted_ = false;
    float shown_ = 0.0f; // percent, gliding after the health
    int last_ = 0, low_ = 0, most_ = 0;
    double hit_at_ = kNever, heal_at_ = kNever, fainted_at_ = 0.0, rose_at_ = 0.0, window_at_ = 0.0, before_ = 0.0, breath_at_ = -1.0;
    int told_ = kSystem;
    double told_at_ = kNever;
};

} // namespace mhf::mhfu
