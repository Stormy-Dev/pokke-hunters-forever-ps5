// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The controller's vibration in a quest (docs/06-mhfu-module.md section 9): what the hunter feels, from the hunter's
// health and action. Only the decisions, so that they run in a test; rumble.hpp
// reads the game.

#include <algorithm>
#include <cstdint>
#include <optional>

namespace mhf::mhfu {

struct RumblePulse {
    float low = 0.0f, high = 0.0f; // the heavy and the light motor, 0..1
    int ms = 0;
    bool operator==(const RumblePulse &) const = default;
};

// The hunter as the game has them now (fight_bot.hpp explains the action's group and step).
struct RumbleView {
    int health = 0, health_most = 0;
    std::uint8_t group = 0, step = 0;
    double now = 0.0; // seconds
};

// Rare on purpose (the player, 2026-12-31: taps for steps, tremors, roars and the hunter's own blows were a nuisance): only
// what really hits the hunter is felt, a hard hit or being thrown off their feet, and once for each.
class RumbleLogic {
public:
    // Outside quests, in a menu, with another hunter: what comes next is not compared with what was.
    void reset() { known_ = false; }

    // The pulse to start now, if any. `strength`: 0..1, the player's choice.
    std::optional<RumblePulse> next(const RumbleView &view, float strength) {
        const bool known = known_;
        const RumbleView before = before_;
        known_ = true;
        before_ = view;
        if (!known || strength <= 0.0f || view.health_most <= 0) return std::nullopt;
        RumblePulse pulse;
        // A hard hit. Another most (a meal, the start of a quest) sets the health anew: no hit.
        const int lost = before.health_most == view.health_most ? before.health - view.health : 0;
        const float share = static_cast<float>(lost) / static_cast<float>(view.health_most);
        if (share >= kHardHit) {
            const float weight = std::min(1.0f, 2.0f * share);
            pulse = {0.5f + 0.5f * weight, 0.4f + 0.4f * weight, 180 + static_cast<int>(200.0f * weight)};
        }
        // Thrown off their feet.
        const bool begins = before.group != view.group || before.step != view.step;
        if (view.group == kMonstersDoing && begins && (view.step == kThrown || view.step == kThrownFar) && pulse.low < 0.7f)
            pulse = {0.7f, 0.4f, std::max(pulse.ms, 260)};
        // The hit and the fall it causes are one, and a hunter hit again and again is not shaken all the while.
        if (pulse.ms == 0 || view.now < quiet_until_) return std::nullopt;
        quiet_until_ = view.now + kQuiet;
        pulse.low = std::min(1.0f, pulse.low * strength);
        pulse.high = std::min(1.0f, pulse.high * strength);
        return pulse;
    }

    static constexpr float kHardHit = 0.15f; // of the most health, lost at once
    static constexpr double kQuiet = 2.0;    // seconds after a pulse without another
    static constexpr std::uint8_t kMonstersDoing = 2, kThrown = 2, kThrownFar = 5;

private:
    RumbleView before_{};
    bool known_ = false;
    double quiet_until_ = 0.0;
};

// The menu's choice (0 off, 1 soft, 2 normal, 3 strong) as a strength.
[[nodiscard]] constexpr float rumble_strength(int choice) {
    return choice <= 0 ? 0.0f : choice == 1 ? 0.4f : choice == 2 ? 0.7f : 1.0f;
}

} // namespace mhf::mhfu
