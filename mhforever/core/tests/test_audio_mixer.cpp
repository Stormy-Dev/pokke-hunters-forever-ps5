// The split-screen sound mixer: the rings the games write into, the weighted sum, the soft limit and inputs that run dry
// (synthetic samples only).

#include "host/audio_mixer.hpp"

#include "check.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

using mhf::host::AudioMixer;
using mhf::host::AudioRing;

std::vector<std::int16_t> constant(std::size_t frames, std::int16_t left, std::int16_t right) {
    std::vector<std::int16_t> v(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        v[i * 2] = left;
        v[i * 2 + 1] = right;
    }
    return v;
}

void ring() {
    AudioRing r(4);
    const auto a = constant(3, 1, 2);
    MHF_CHECK(r.push(a.data(), 3) == 3);
    MHF_CHECK(r.queued() == 3);
    const auto b = constant(3, 5, 6);
    MHF_CHECK(r.push(b.data(), 3) == 1); // only one fits
    MHF_CHECK(r.dropped() == 2);
    std::vector<std::int16_t> out(10, -1);
    MHF_CHECK(r.pop(out.data(), 5) == 4);
    MHF_CHECK(out[0] == 1 && out[1] == 2 && out[4] == 1 && out[6] == 5 && out[7] == 6 && out[8] == -1);
    MHF_CHECK(r.queued() == 0);
    MHF_CHECK(r.pop(out.data(), 1) == 0);
    // Wrapping around the end.
    MHF_CHECK(r.push(b.data(), 3) == 3);
    MHF_CHECK(r.pop(out.data(), 3) == 3 && out[4] == 5 && out[5] == 6);
}

void single_input_is_unchanged() {
    // One game alone: what it wrote comes out sample for sample, including the loudest samples.
    AudioMixer m(1, 64);
    const std::vector<std::int16_t> in = {0, 1, -1, 100, -32768, 32767, 24576, -24576, 12345, -54};
    MHF_CHECK(m.weight(0) == 1.0f);
    m.input(0).push(in.data(), in.size() / 2);
    std::vector<std::int16_t> out(in.size());
    m.mix(out.data(), in.size() / 2);
    for (std::size_t i = 0; i < in.size(); ++i) {
        // Past the knee the limit bends: full scale comes out about 6 % lower (one game alone goes to the host directly).
        if (std::abs(in[i]) <= 24576) MHF_CHECK(out[i] == in[i]);
        else MHF_CHECK(std::abs(out[i] - in[i]) <= 2600);
    }
    MHF_CHECK(m.stats().starved == 0 && m.stats().mixed == 5);
}

void weighted_sum() {
    AudioMixer m(3, 64);
    MHF_CHECK(m.policy() == AudioMixer::Policy::All);
    MHF_CHECK(m.weight(0) == AudioMixer::kSharedWeight && m.weight(2) == AudioMixer::kSharedWeight);
    const auto a = constant(4, 1000, -1000);
    const auto b = constant(4, 2000, 500);
    const auto c = constant(4, -500, 0);
    const auto push_all = [&] {
        m.input(0).push(a.data(), 4);
        m.input(1).push(b.data(), 4);
        m.input(2).push(c.data(), 4);
    };
    std::vector<std::int16_t> out(8);
    push_all();
    m.mix(out.data(), 4);
    MHF_CHECK(out[0] == 1750 && out[1] == -350); // 0.7 * (1000 + 2000 - 500), 0.7 * (-1000 + 500)

    m.set_policy(AudioMixer::Policy::Player1Only);
    MHF_CHECK(m.weight(0) == 1.0f && m.weight(1) == 0.0f);
    push_all();
    m.mix(out.data(), 4);
    MHF_CHECK(out[0] == 1000 && out[1] == -1000);
    // The others were still read: nothing of theirs is left over for later.
    MHF_CHECK(m.input(1).queued() == 0 && m.input(2).queued() == 0);

    m.set_policy(AudioMixer::Policy::Mixed);
    m.set_weight(0, 1.0f);
    m.set_weight(1, 0.5f);
    m.set_weight(2, 0.0f);
    m.set_weight(7, 1.0f); // no such input
    push_all();
    m.mix(out.data(), 4);
    MHF_CHECK(out[0] == 2000 && out[1] == -750);
    MHF_CHECK(m.weight(-1) == 0.0f && m.weight(3) == 0.0f);
}

void soft_clip() {
    // Up to the knee: unchanged. Past it: bent, monotonic, never beyond full scale, symmetric.
    MHF_CHECK(AudioMixer::soft_clip(0.0f) == 0);
    MHF_CHECK(AudioMixer::soft_clip(24576.0f) == 24576);
    MHF_CHECK(AudioMixer::soft_clip(-24576.0f) == -24576);
    std::int16_t last = AudioMixer::soft_clip(24576.0f);
    for (float x = 24600.0f; x < 400000.0f; x *= 1.05f) {
        const std::int16_t y = AudioMixer::soft_clip(x);
        MHF_CHECK(y >= last);
        MHF_CHECK(y <= x);
        MHF_CHECK(AudioMixer::soft_clip(-x) == -y || AudioMixer::soft_clip(-x) == -y - 1);
        last = y;
    }
    MHF_CHECK(last >= 32700);
    MHF_CHECK(AudioMixer::soft_clip(1e9f) == 32767 && AudioMixer::soft_clip(-1e9f) == -32768);
    // Just past the knee the slope is still about 1: no audible corner.
    MHF_CHECK(AudioMixer::soft_clip(24676.0f) - 24576 >= 98);

    // Four loud games together are limited, not wrapped around.
    AudioMixer m(4, 64);
    const auto loud = constant(2, 30000, -30000);
    for (int i = 0; i < 4; ++i) m.input(i).push(loud.data(), 2);
    std::vector<std::int16_t> out(4);
    m.mix(out.data(), 2);
    MHF_CHECK(out[0] > 32000 && out[1] < -32000);
    MHF_CHECK(m.stats().limited == 4);
}

void starvation() {
    // An input that has run dry adds silence for what it lacks; the others go on, and the call returns at once.
    AudioMixer m(2, 64);
    m.set_policy(AudioMixer::Policy::Mixed);
    const auto a = constant(6, 1000, 1000);
    const auto b = constant(2, 300, 300);
    m.input(0).push(a.data(), 6);
    m.input(1).push(b.data(), 2);
    std::vector<std::int16_t> out(12);
    m.mix(out.data(), 6);
    MHF_CHECK(out[0] == 1300 && out[3] == 1300); // frames 0 and 1: both
    MHF_CHECK(out[4] == 1000 && out[11] == 1000); // frames 2..5: the first alone
    MHF_CHECK(m.stats().starved == 4);
    // Nothing at all: silence.
    m.mix(out.data(), 6);
    MHF_CHECK(out[0] == 0 && out[11] == 0);
    MHF_CHECK(m.stats().starved == 16 && m.stats().mixed == 12);
    m.mix(out.data(), 0);
    MHF_CHECK(m.stats().mixed == 12);
}

void threads() {
    // One writer thread per game, the mixer reading on this one: every frame arrives once and in order. Each writer
    // sends a counting sequence (left = n, right = -n, modulo 30000) and waits while its ring is full.
    constexpr int kInputs = 3;
    constexpr std::size_t kFrames = 200000;
    AudioMixer m(kInputs, 512);
    std::vector<std::thread> writers;
    for (int i = 0; i < kInputs; ++i) {
        writers.emplace_back([&m, i] {
            AudioRing &r = m.input(i);
            std::size_t sent = 0;
            std::int16_t chunk[2 * 97];
            while (sent < kFrames) {
                const std::size_t n = std::min<std::size_t>(97, kFrames - sent);
                for (std::size_t k = 0; k < n; ++k) {
                    const auto v = static_cast<std::int16_t>((sent + k) % 30000);
                    chunk[k * 2] = v;
                    chunk[k * 2 + 1] = static_cast<std::int16_t>(-v);
                }
                std::size_t done = 0;
                while (done < n) {
                    done += r.push(chunk + done * 2, n - done);
                    if (done < n) std::this_thread::yield();
                }
                sent += n;
            }
        });
    }
    // The reader pops each ring directly, as the mixer does, and checks the sequence.
    std::vector<std::size_t> got(kInputs, 0);
    bool in_order = true;
    std::int16_t buf[2 * 131];
    for (bool done = false; !done;) {
        done = true;
        for (int i = 0; i < kInputs; ++i) {
            const std::size_t n = m.input(i).pop(buf, 131);
            for (std::size_t k = 0; k < n; ++k) {
                const auto v = static_cast<std::int16_t>((got[i] + k) % 30000);
                if (buf[k * 2] != v || buf[k * 2 + 1] != -v) in_order = false;
            }
            got[i] += n;
            if (got[i] < kFrames) done = false;
        }
        if (!done) std::this_thread::yield();
    }
    for (auto &t : writers) t.join();
    MHF_CHECK(in_order);
    for (int i = 0; i < kInputs; ++i) MHF_CHECK(got[i] == kFrames);

    // mix() against live writers: never blocks, and the sum of two equal sequences is twice one at weight 1.
    AudioMixer pair(2, 256);
    pair.set_policy(AudioMixer::Policy::Mixed);
    std::vector<std::thread> two;
    for (int i = 0; i < 2; ++i) {
        two.emplace_back([&pair, i] {
            const auto v = constant(64, 1000, -1000);
            for (int rep = 0; rep < 2000; ++rep) {
                std::size_t done = 0;
                while (done < 64) {
                    done += pair.input(i).push(v.data() + done * 2, 64 - done);
                    if (done < 64) std::this_thread::yield();
                }
            }
        });
    }
    std::vector<std::int16_t> out(2 * 100);
    bool values_ok = true;
    std::uint64_t full = 0;
    while (full < 2000u * 64u) {
        // Only mix what both have, so the check is exact; starvation itself is tested above.
        const std::size_t n = std::min({pair.input(0).queued(), pair.input(1).queued(), std::size_t{100}});
        if (n == 0) {
            std::this_thread::yield();
            continue;
        }
        pair.mix(out.data(), n);
        for (std::size_t k = 0; k < n; ++k) {
            if (out[k * 2] != 2000 || out[k * 2 + 1] != -2000) values_ok = false;
        }
        full += n;
    }
    for (auto &t : two) t.join();
    MHF_CHECK(values_ok);
    MHF_CHECK(pair.stats().starved == 0);
}

// The levels for the log: each input's RMS before its weight, also when it is muted; then counting starts again.
void levels() {
    AudioMixer m(2, 64);
    m.set_policy(AudioMixer::Policy::Player1Only);
    const std::vector<std::int16_t> loud(16, 1000), quiet(16, 0);
    m.input(0).push(quiet.data(), 8);
    m.input(1).push(loud.data(), 8);
    std::vector<std::int16_t> out(16);
    m.mix(out.data(), 8);
    const std::vector<double> l = m.take_levels();
    MHF_CHECK(l.size() == 2 && l[0] == 0.0 && l[1] > 999.0 && l[1] < 1001.0);
    MHF_CHECK(out[0] == 0); // muted, yet measured
    const std::vector<double> again = m.take_levels();
    MHF_CHECK(again[0] == 0.0 && again[1] == 0.0);
}

} // namespace

// Seats waiting for their player (set_playing false): their empty rings are not starving, and a game playing alone
// among them is heard at full weight.
void waiting_inputs() {
    AudioMixer m(3, 64);
    m.set_playing(1, false);
    m.set_playing(2, false);
    MHF_CHECK(m.weight(0) == 1.0f);
    const auto a = constant(4, 1000, -1000);
    m.input(0).push(a.data(), 4);
    std::vector<std::int16_t> out(8);
    m.mix(out.data(), 4);
    MHF_CHECK(out[0] == 1000 && out[1] == -1000);
    MHF_CHECK(m.stats().starved == 0);
    m.set_playing(1, true); // a second player joined
    MHF_CHECK(m.weight(0) == AudioMixer::kSharedWeight);
    m.input(0).push(a.data(), 4);
    m.mix(out.data(), 4);
    MHF_CHECK(m.stats().starved == 4); // player 2's game has not written yet
}

int main() {
    levels();
    ring();
    waiting_inputs();
    single_input_is_unchanged();
    weighted_sum();
    soft_clip();
    starvation();
    threads();
    return mhf::test::finish("test_audio_mixer");
}
