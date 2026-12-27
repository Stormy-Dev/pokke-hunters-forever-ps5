#pragma once

// The arithmetic of a higher logic frame rate (logic_rate.hpp), apart from the game so it can be tested without it.
// Freedom Unite's logic runs once per frame at 30 fps and counts in those frames; at `factor` times that rate a step
// made every frame has to be `factor` times smaller, or made on one frame in `factor` only.

#include <cstdint>
#include <cstdlib>

namespace mhf::mhfu {

// The logic frames: a count the host advances once per game frame. A whole step that cannot be divided (a counter
// going down by 1) is made on the frames this gate opens, one in `factor`, all at the same frames for every object.
class FrameGate {
public:
    void set_factor(unsigned factor) noexcept { factor_ = factor == 0 ? 1 : factor; }
    [[nodiscard]] unsigned factor() const noexcept { return factor_; }
    void advance() noexcept { ++frame_; }
    [[nodiscard]] std::uint64_t frame() const noexcept { return frame_; }
    // Whether this frame makes the whole steps (always at factor 1).
    [[nodiscard]] bool open() const noexcept { return frame_ % factor_ == 0; }

private:
    unsigned factor_{1};
    std::uint64_t frame_{};
};

// An integer amount made every frame (a turn of the camera), divided by the factor without losing the rest: what does
// not divide is carried to the next frames, so `factor` frames add up to exactly the amount (0x47E at 120 fps: 287,
// 288, 287, 288). A change of direction starts afresh.
class IntegerShare {
public:
    [[nodiscard]] std::int32_t share(std::int32_t amount, unsigned factor) noexcept {
        if (factor <= 1) {
            rest_ = 0;
            return amount;
        }
        if ((amount < 0) != (rest_ < 0)) rest_ = 0;
        const std::int64_t total = static_cast<std::int64_t>(amount) + rest_;
        const std::int64_t part = total / static_cast<std::int64_t>(factor); // toward zero
        rest_ = total - part * static_cast<std::int64_t>(factor);
        return static_cast<std::int32_t>(part);
    }

private:
    std::int64_t rest_{};
};

// A float's bits divided by the factor (the game keeps floats in integer registers before moving them to the FPU).
[[nodiscard]] inline float divided(float value, unsigned factor) noexcept {
    return factor <= 1 ? value : value / static_cast<float>(factor);
}

} // namespace mhf::mhfu
