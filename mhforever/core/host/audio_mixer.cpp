#include "host/audio_mixer.hpp"

#include <algorithm>
#include <cmath>

namespace mhf::host {

AudioRing::AudioRing(std::size_t capacity_frames)
    : ring_(std::max<std::size_t>(capacity_frames, 1) * 2), capacity_(std::max<std::size_t>(capacity_frames, 1)) {}

std::size_t AudioRing::push(const std::int16_t *stereo, std::size_t frames) {
    const std::uint64_t w = written_.load(std::memory_order_relaxed);
    const std::uint64_t r = read_.load(std::memory_order_acquire);
    const std::size_t room = capacity_ - static_cast<std::size_t>(w - r);
    const std::size_t take = std::min(room, frames);
    for (std::size_t i = 0; i < take; ++i) {
        const std::size_t at = static_cast<std::size_t>((w + i) % capacity_) * 2;
        ring_[at] = stereo[i * 2];
        ring_[at + 1] = stereo[i * 2 + 1];
    }
    written_.store(w + take, std::memory_order_release);
    if (take < frames) dropped_.fetch_add(frames - take, std::memory_order_relaxed);
    return take;
}

std::size_t AudioRing::pop(std::int16_t *stereo, std::size_t frames) {
    const std::uint64_t r = read_.load(std::memory_order_relaxed);
    const std::uint64_t w = written_.load(std::memory_order_acquire);
    const std::size_t take = std::min(static_cast<std::size_t>(w - r), frames);
    for (std::size_t i = 0; i < take; ++i) {
        const std::size_t at = static_cast<std::size_t>((r + i) % capacity_) * 2;
        stereo[i * 2] = ring_[at];
        stereo[i * 2 + 1] = ring_[at + 1];
    }
    read_.store(r + take, std::memory_order_release);
    return take;
}

std::size_t AudioRing::queued() const {
    const std::uint64_t r = read_.load(std::memory_order_acquire);
    const std::uint64_t w = written_.load(std::memory_order_acquire);
    return static_cast<std::size_t>(w - r); // read_ first: written_ only grows and never trails read_
}

AudioMixer::AudioMixer(int inputs, std::size_t ring_frames)
    : weights_(static_cast<std::size_t>(std::max(inputs, 1)), 1.0f), playing_(weights_.size(), true), energy_(weights_.size(), 0.0) {
    for (int i = 0; i < std::max(inputs, 1); ++i) rings_.push_back(std::make_unique<AudioRing>(ring_frames));
}

void AudioMixer::set_weight(int index, float weight) {
    if (index >= 0 && index < inputs()) weights_[static_cast<std::size_t>(index)] = std::clamp(weight, 0.0f, 4.0f);
}

void AudioMixer::set_playing(int index, bool playing) {
    if (index >= 0 && index < inputs()) playing_[static_cast<std::size_t>(index)] = playing;
}

float AudioMixer::weight(int index) const {
    if (index < 0 || index >= inputs()) return 0.0f;
    switch (policy_) {
    case Policy::All: return std::count(playing_.begin(), playing_.end(), true) <= 1 ? 1.0f : kSharedWeight;
    case Policy::Player1Only: return index == 0 ? 1.0f : 0.0f;
    case Policy::Mixed: return weights_[static_cast<std::size_t>(index)];
    }
    return 0.0f;
}

std::int16_t AudioMixer::soft_clip(float sum) {
    constexpr float kFull = 32768.0f;
    constexpr float kKnee = 0.75f * kFull;
    const float a = std::fabs(sum);
    if (a <= kKnee) return static_cast<std::int16_t>(std::lround(sum));
    // Past the knee: tanh, with the slope 1 at the knee, so the curve has no corner, and full scale as its limit.
    const float bent = kKnee + (kFull - kKnee) * std::tanh((a - kKnee) / (kFull - kKnee));
    const long v = std::lround(std::copysign(bent, sum));
    return static_cast<std::int16_t>(std::clamp<long>(v, -32768, 32767));
}

void AudioMixer::mix(std::int16_t *out, std::size_t frames) {
    if (frames == 0) return;
    sum_.assign(frames * 2, 0.0f);
    scratch_.resize(frames * 2);
    for (int i = 0; i < inputs(); ++i) {
        AudioRing &ring = *rings_[static_cast<std::size_t>(i)];
        const float w = weight(i);
        // A silent input is still read, so that its ring does not fill up and hold old sound.
        const std::size_t got = ring.pop(scratch_.data(), frames);
        if (playing_[static_cast<std::size_t>(i)]) stats_.starved += frames - got;
        double &energy = energy_[static_cast<std::size_t>(i)];
        for (std::size_t k = 0; k < got * 2; ++k) energy += static_cast<double>(scratch_[k]) * static_cast<double>(scratch_[k]);
        if (w == 0.0f) continue;
        for (std::size_t k = 0; k < got * 2; ++k) sum_[k] += w * static_cast<float>(scratch_[k]);
    }
    for (std::size_t k = 0; k < frames * 2; ++k) {
        if (std::fabs(sum_[k]) > 0.75f * 32768.0f) ++stats_.limited;
        out[k] = soft_clip(sum_[k]);
    }
    stats_.mixed += frames;
    energy_frames_ += frames;
}

std::vector<double> AudioMixer::take_levels() {
    std::vector<double> levels(energy_.size(), 0.0);
    for (std::size_t i = 0; i < energy_.size(); ++i) {
        if (energy_frames_ > 0) levels[i] = std::sqrt(energy_[i] / static_cast<double>(energy_frames_ * 2));
        energy_[i] = 0.0;
    }
    energy_frames_ = 0;
    return levels;
}

} // namespace mhf::host
