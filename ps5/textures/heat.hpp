// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Sharpening a whole disc keeps the console busy for minutes, more than a game does. One that cools badly (years of dust) helps itself by running
// slower. A title is not told the temperature (libkernel's two questions answer 0x80020002 in its sandbox), but it sees that: the same work takes
// longer than it did. Then the work gets breaks, until it is as quick as before.

#include <algorithm>
#include <cstdint>

namespace mhf::ps5 {

class Heat {
public:
    static constexpr int kRuns = 20;                  // looked at together, about two seconds of work: one alone may be late for many reasons
    static constexpr float kSlow = 1.3f, kMost = 2.0f; // times as long as the quickest (small pictures alone make it 1.18); the longest break, times the work before it
    // After every run. How long to rest now, times as long as the run took.
    float rest(std::uint64_t microseconds, std::uint64_t texels) {
        time_ += microseconds;
        texels_ += texels;
        if (++runs_ == kRuns) {
            const float now = static_cast<float>(time_) / static_cast<float>(std::max<std::uint64_t>(1, texels_));
            quickest_ = quickest_ == 0 ? now : std::min(quickest_, now);
            slower_ = quickest_ > 0 ? now / quickest_ : 1.0f;
            slowest_ = std::max(slowest_, slower_);
            share_ = slower_ < kSlow ? 0.0f : std::min(kMost, 0.5f + (slower_ - kSlow) * 3.0f);
            time_ = texels_ = 0;
            runs_ = 0;
        }
        return share_;
    }
    [[nodiscard]] float slower() const { return slower_; }   // the last ones, times as long as the quickest
    [[nodiscard]] float slowest() const { return slowest_; } // the most that has been

private:
    std::uint64_t time_{}, texels_{};
    int runs_{};
    float quickest_{}, slower_{1}, slowest_{1}, share_{};
};

} // namespace mhf::ps5
