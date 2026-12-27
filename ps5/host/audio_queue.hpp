#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
// The sound between the game and AudioOut: the game queues interleaved s16 stereo at its rate (44100 Hz), the output
// thread pulls grains at the device's rate (48000 Hz), resampled linearly and played `speed` times as fast. Missing
// input is silence (counted). Pure and thread-safe, so it is tested on the PC.

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace mhf::ps5 {

class AudioQueue {
public:
    AudioQueue(int in_rate, int out_rate, std::size_t capacity_frames);

    // Appends frames; what does not fit is dropped (returns how many were taken).
    std::size_t push(const std::int16_t *stereo, std::size_t frames);
    // Fills `frames` output frames (interleaved stereo).
    void pull(std::int16_t *stereo, std::size_t frames);

    [[nodiscard]] std::size_t queued() const;
    void set_speed(float speed);

    struct Stats {
        std::uint64_t pulled{}, starved{}, dropped{};
    };
    [[nodiscard]] Stats stats() const;

private:
    [[nodiscard]] std::int16_t at(std::size_t frame, int channel) const {
        return ring_[((head_ + frame) % cap_) * 2 + static_cast<std::size_t>(channel)];
    }

    mutable std::mutex mutex_;
    std::vector<std::int16_t> ring_;
    std::size_t cap_, head_{}, count_{};
    double step_;      // input frames per output frame at speed 1
    double speed_{1.0};
    double pos_{};     // fraction between frame 0 and 1 of the queue
    Stats stats_;
};

} // namespace mhf::ps5
