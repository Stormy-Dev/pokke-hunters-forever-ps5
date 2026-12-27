#pragma once

// The sound of several games in one process (split screen): each game's thread writes its output into a ring of its own
// (AudioRing, one writer and one reader, no lock), and the host's main thread mixes them into what goes to
// Host::queue_audio: a weighted sum, softly limited instead of wrapping or hard clipping. A ring that has run dry adds
// silence for what it lacks; the mix never waits for a game. Interleaved signed 16-bit stereo throughout. Pure, so it is
// tested on the PC.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace mhf::host {

// One writer thread and one reader thread.
class AudioRing {
public:
    explicit AudioRing(std::size_t capacity_frames);

    // Writer: appends frames; what does not fit is dropped. Returns how many were taken.
    std::size_t push(const std::int16_t *stereo, std::size_t frames);
    // Reader: takes up to `frames` frames from the front. Returns how many there were.
    std::size_t pop(std::int16_t *stereo, std::size_t frames);

    // Either side; the other may change it meanwhile.
    [[nodiscard]] std::size_t queued() const;
    [[nodiscard]] std::size_t capacity() const { return capacity_; }
    [[nodiscard]] std::uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }

private:
    std::vector<std::int16_t> ring_;
    std::size_t capacity_;
    std::atomic<std::uint64_t> written_{0}; // frames, ever: changed by the writer only
    std::atomic<std::uint64_t> read_{0};    // frames, ever: changed by the reader only
    std::atomic<std::uint64_t> dropped_{0};
};

class AudioMixer {
public:
    enum class Policy {
        All,         // every game at the same weight (1 alone, kSharedWeight with others)
        Player1Only, // only the first game is heard
        Mixed,       // each game at the weight set_weight() gave it (default 1)
    };
    static constexpr float kSharedWeight = 0.7f;

    // `inputs` rings (one per game) of `ring_frames` frames each.
    AudioMixer(int inputs, std::size_t ring_frames);

    [[nodiscard]] int inputs() const { return static_cast<int>(rings_.size()); }
    // The ring game `index` writes into (from its own thread).
    [[nodiscard]] AudioRing &input(int index) { return *rings_[static_cast<std::size_t>(index)]; }

    // The settings below and mix() are for the reader's thread only.
    void set_policy(Policy policy) { policy_ = policy; }
    [[nodiscard]] Policy policy() const { return policy_; }
    void set_weight(int index, float weight);
    // Whether a game writes into input `index` (all do at first): one that does not (a seat waiting for its player) is
    // neither counted as starved nor as one of the games sharing the sound.
    void set_playing(int index, bool playing);
    // The weight input `index` is mixed at now, under the policy.
    [[nodiscard]] float weight(int index) const;

    // Fills `frames` frames of `out` with the mix of every ring, taking that much from each.
    void mix(std::int16_t *out, std::size_t frames);

    struct Stats {
        std::uint64_t mixed{};   // frames produced
        std::uint64_t starved{}; // frames an input had to give and lacked (silence instead), summed over inputs
        std::uint64_t limited{}; // samples that went past the soft limit's knee
    };
    [[nodiscard]] const Stats &stats() const { return stats_; }
    // How loud each input was since the last call (RMS of its samples before weighting, full scale 32768), for the log:
    // what each game plays, whether it is heard or not.
    [[nodiscard]] std::vector<double> take_levels();

    // The soft limit, on one sample of the weighted sum (full scale = 32768): unchanged up to the knee (3/4 of full
    // scale), then bending smoothly towards full scale, which it never passes.
    [[nodiscard]] static std::int16_t soft_clip(float sum);

private:
    std::vector<std::unique_ptr<AudioRing>> rings_;
    std::vector<float> weights_;
    std::vector<bool> playing_;
    Policy policy_ = Policy::All;
    std::vector<std::int16_t> scratch_;
    std::vector<float> sum_;
    std::vector<double> energy_; // per input, since take_levels()
    std::uint64_t energy_frames_{};
    Stats stats_;
};

} // namespace mhf::host
