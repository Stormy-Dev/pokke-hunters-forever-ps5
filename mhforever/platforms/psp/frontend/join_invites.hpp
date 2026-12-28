#pragma once

// Which controllers without a seat the hint over the game names ("Sam: press Cross to play"): each for a few seconds, once
// when it first could join, and again whenever a button is pressed on it. A controller can stay listed for as long as its
// owner is signed in although nobody holds it (a console lists the signed-in users' controllers, switched off or not), and
// the hint stayed over the game all that time. Joining does not depend on it: Cross joins with or without the hint.

#include "host/host.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <vector>

namespace mhf::psp {

class JoinInvites {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kShown{8};

    // A button is down (not a stick, which may drift).
    [[nodiscard]] static bool any_button(const host::GamepadState &s) {
        return s.south || s.east || s.west || s.north || s.left_shoulder || s.right_shoulder || s.start || s.select || s.guide || s.up ||
               s.down || s.left || s.right;
    }

    // One step for a controller that could join: whether the hint names it now.
    bool invite(std::uint64_t id, bool pressed, Clock::time_point now) {
        auto it = std::find_if(known_.begin(), known_.end(), [id](const Known &k) { return k.id == id; });
        if (it == known_.end()) {
            known_.push_back({id, now + kShown});
            return true;
        }
        if (pressed) it->until = now + kShown;
        return now < it->until;
    }

private:
    struct Known {
        std::uint64_t id{};
        Clock::time_point until;
    };
    std::vector<Known> known_; // for the whole session: one that was off for a while is not announced again
};

} // namespace mhf::psp
