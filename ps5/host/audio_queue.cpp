// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_queue.hpp"

#include <algorithm>
#include <cmath>

namespace mhf::ps5 {

AudioQueue::AudioQueue(int in_rate, int out_rate, std::size_t capacity_frames)
    : ring_(std::max<std::size_t>(capacity_frames, 2) * 2), cap_(std::max<std::size_t>(capacity_frames, 2)),
      step_(static_cast<double>(in_rate) / static_cast<double>(out_rate)) {}

std::size_t AudioQueue::push(const std::int16_t *stereo, std::size_t frames) {
    std::lock_guard lock(mutex_);
    const std::size_t room = cap_ - count_;
    const std::size_t take = std::min(room, frames);
    for (std::size_t i = 0; i < take; ++i) {
        const std::size_t at = ((head_ + count_ + i) % cap_) * 2;
        ring_[at] = stereo[i * 2];
        ring_[at + 1] = stereo[i * 2 + 1];
    }
    count_ += take;
    stats_.dropped += frames - take;
    return take;
}

void AudioQueue::pull(std::int16_t *out, std::size_t frames) {
    std::lock_guard lock(mutex_);
    const double step = step_ * speed_;
    for (std::size_t i = 0; i < frames; ++i) {
        // Between queued frame 0 and 1; once fewer than two are queued, the last sample holds (silence fades in).
        if (count_ < 2) {
            out[i * 2] = 0;
            out[i * 2 + 1] = 0;
            ++stats_.starved;
            continue;
        }
        const double f = pos_;
        for (int c = 0; c < 2; ++c) {
            const double a = at(0, c), b = at(1, c);
            const double v = a + (b - a) * f;
            out[i * 2 + static_cast<std::size_t>(c)] = static_cast<std::int16_t>(std::lround(std::clamp(v, -32768.0, 32767.0)));
        }
        pos_ += step;
        const auto whole = static_cast<std::size_t>(pos_);
        if (whole > 0) {
            const std::size_t drop = std::min(whole, count_ - 1); // keep the frame we interpolate from
            head_ = (head_ + drop) % cap_;
            count_ -= drop;
            pos_ -= static_cast<double>(whole);
        }
        ++stats_.pulled;
    }
}

std::size_t AudioQueue::queued() const {
    std::lock_guard lock(mutex_);
    return count_;
}

void AudioQueue::set_speed(float speed) {
    std::lock_guard lock(mutex_);
    speed_ = std::clamp(static_cast<double>(speed), 0.5, 2.0);
}

AudioQueue::Stats AudioQueue::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

} // namespace mhf::ps5
