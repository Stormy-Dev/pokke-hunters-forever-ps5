// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// How long the network rests between its steps while a game plays: as little as the game's pictures allow. The players, the
// resolution and the settings all show in one thing, whether a picture comes late. So it works faster step by step while none
// does, and slower when some do in two looks running: an area that opens makes some late too, once, with the network or without.

#include <algorithm>
#include <cstdint>

namespace mhf::ps5 {

class Pace {
public:
    static constexpr float kFirst = 1.5f, kLeast = 0.25f, kMost = 3.0f; // times as long as the step before took
    static constexpr double kLook = 3.0, kAgain = 60.0;                 // seconds

    // `now` in seconds, `late`: pictures that came late since the game began.
    float rest(double now, std::uint32_t late) {
        if (from_ < 0) from_ = now, seen_ = late;
        if (now - from_ < kLook) return rest_;
        const std::uint32_t came_late = late - seen_;
        from_ = now, seen_ = late;
        bad_ = came_late >= 2 ? bad_ + 1 : 0; // one now and then comes without the network too
        if (bad_ >= 2) {
            limit_ = std::min(rest_ * 1.2f, kMost);
            limit_until_ = now + kAgain; // what was too fast is not tried again at once
            rest_ = std::min(rest_ * 1.5f, kMost);
            good_ = 0;
        } else if (came_late == 0 && ++good_ >= 2) {
            good_ = 0;
            rest_ = std::max(rest_ * 0.8f, now < limit_until_ ? std::min(limit_, rest_) : kLeast);
        }
        return rest_;
    }

private:
    float rest_ = kFirst, limit_ = kLeast;
    double from_ = -1, limit_until_ = -1;
    std::uint32_t seen_{};
    int good_{}, bad_{};
};

} // namespace mhf::ps5
