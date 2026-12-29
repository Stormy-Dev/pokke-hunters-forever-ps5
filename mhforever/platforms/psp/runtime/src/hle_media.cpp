// sceAudio (movies: hle_mpeg.cpp; sceUtility dialogs: hle_utility.cpp; sceSasCore: hle_sas.cpp; sceAtrac3plus:
// hle_atrac.cpp).
//
// The audio channels pace themselves in real time and hand the mixer what the game sends; the guest's own mixing,
// voices and music are elsewhere. Savedata requests are carried out for real by hle_savedata.cpp.

#include "hle.hpp"
#include "kernel.hpp"

#include "mhf/psp/host.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace mhf::psp::hle {

namespace {

Kernel &k(Runtime &rt) { return rt.kernel(); }

// ---------------------------------------------------------------- sceAudio

constexpr int kChannels = 8;
constexpr std::uint32_t kSampleRate = 44100;

struct StereoFrame {
    std::int16_t left;
    std::int16_t right;
};

struct AudioChannel {
    bool reserved{};
    std::uint32_t samples{};
    std::uint32_t format{}; // 0 stereo, 0x10 mono
    std::uint64_t busy_until{};
    std::deque<StereoFrame> queue; // stereo frames waiting for the host mixer
    bool primed{};                  // the host mixer is consuming this channel (see mix_audio)
    std::uint32_t since_drop{};     // frames mixed since the mixer last dropped one to catch up (see mix_audio)
    std::uint32_t feeder{};         // the thread that last played a block of sound (more than kShortest frames)
};
constexpr std::uint32_t kShortest = 64; // the shortest block sceAudio takes
// The channels of one console.
struct AudioState {
    std::array<AudioChannel, kChannels> channels{};
    std::atomic<bool> smooth_music_changes{false}; // --smooth-music-changes
};
std::array<AudioChannel, kChannels> &channels(Runtime &rt) { return rt.state<AudioState>().channels; }
constexpr std::size_t kMaxQueuedFrames = 44100 / 4; // 250 ms per channel

void enqueue_pcm(Runtime &rt, AudioChannel &c, std::uint32_t buffer, std::uint32_t left_volume,
                 std::uint32_t right_volume) {
    if (buffer == 0) return;
    const bool mono = (c.format & 0x10u) != 0;
    auto &mem = rt.memory();
    for (std::uint32_t i = 0; i < c.samples; ++i) {
        std::int32_t l, r;
        if (mono) {
            l = r = static_cast<std::int16_t>(mem.load16(buffer + i * 2u));
        } else {
            l = static_cast<std::int16_t>(mem.load16(buffer + i * 4u));
            r = static_cast<std::int16_t>(mem.load16(buffer + i * 4u + 2u));
        }
        c.queue.push_back({static_cast<std::int16_t>((l * static_cast<std::int32_t>(left_volume)) >> 15),
                           static_cast<std::int16_t>((r * static_cast<std::int32_t>(right_volume)) >> 15)});
    }
    while (c.queue.size() > kMaxQueuedFrames) c.queue.pop_front();
}

void AudioChReserve(Runtime &rt, Context &ctx) {
    auto &all = channels(rt);
    int ch = sarg(ctx, 0);
    if (ch < 0) {
        for (int i = kChannels - 1; i >= 0; --i) {
            if (!all[static_cast<std::size_t>(i)].reserved) {
                ch = i;
                break;
            }
        }
    }
    if (ch < 0 || ch >= kChannels || all[static_cast<std::size_t>(ch)].reserved) {
        ret(ctx, 0x80260002u); // SCE_AUDIO_ERROR_NO_CHANNELS_AVAILABLE
        return;
    }
    auto &c = all[static_cast<std::size_t>(ch)];
    c.reserved = true;
    c.samples = arg(ctx, 1);
    c.format = arg(ctx, 2);
    c.busy_until = 0;
    c.feeder = 0;
    ret(ctx, static_cast<std::uint32_t>(ch));
}

void AudioChRelease(Runtime &rt, Context &ctx) {
    auto &all = channels(rt);
    const int ch = sarg(ctx, 0);
    if (ch >= 0 && ch < kChannels) all[static_cast<std::size_t>(ch)].reserved = false;
    ret(ctx, 0);
}

// When the output of the channel's next block returns, or 0 for at once. The caller waits, then adds the block's time.
//
// To stop its music, the game's main thread plays two of the shortest blocks at volume 0 on the music thread's channel and
// so waits until the music queued there has played: 25 to 45 ms in which no picture is made. `smooth` lets such a call
// return at once. Nothing the game does next needs the wait: the samples were copied when they were handed over, the music's
// lock is held by the caller either way, and the blocks still take their place in the channel's time, so the music
// thread's next block starts when it did before.
std::uint64_t output_returns_at(AudioChannel &c, std::uint64_t now, std::uint32_t thread, bool silent, bool smooth) {
    // `busy_until` is when everything queued so far will have played. The game may run up to kLead ahead of real
    // time (the hardware queues a block too), and after a short stall it catches up without blocking, so the output
    // stream keeps its real-time rate; after a long pause it restarts from now.
    constexpr std::uint64_t kLead = 20'000, kResync = 100'000;
    if (c.samples > kShortest) c.feeder = thread;
    if (c.busy_until + kResync < now) c.busy_until = now;
    if (c.busy_until <= now + kLead) return 0;
    // Not far ahead: a game that only ever played silence from another thread must still keep to real time.
    constexpr std::uint64_t kFarAhead = 150'000;
    const bool stops_the_music = silent && c.samples == kShortest && c.feeder != 0 && c.feeder != thread;
    if (smooth && stops_the_music && c.busy_until < now + kFarAhead) return 0;
    return c.busy_until - kLead;
}

void output_blocking(Runtime &rt, Context &ctx, bool silent) {
    auto &all = channels(rt);
    const int ch = sarg(ctx, 0);
    if (ch < 0 || ch >= kChannels || !all[static_cast<std::size_t>(ch)].reserved) {
        ret(ctx, 0x80260003u);
        return;
    }
    auto &c = all[static_cast<std::size_t>(ch)];
    const std::uint64_t now = k(rt).now_us();
    const std::uint64_t duration = static_cast<std::uint64_t>(c.samples) * 1'000'000u / kSampleRate;
    const auto *thread = k(rt).current();
    const bool smooth = rt.state<AudioState>().smooth_music_changes.load(std::memory_order_relaxed);
    if (const std::uint64_t until = output_returns_at(c, now, thread != nullptr ? thread->uid : 0, silent, smooth); until != 0) {
        k(rt).wait(Kernel::WaitType::Delay, 0, until);
    }
    c.busy_until += duration;
    ret(ctx, c.samples);
}

// (channel, left volume, right volume, buffer)
void output_panned_blocking(Runtime &rt, Context &ctx) {
    auto &all = channels(rt);
    const int ch = sarg(ctx, 0);
    if (ch >= 0 && ch < kChannels && all[static_cast<std::size_t>(ch)].reserved) {
        enqueue_pcm(rt, all[static_cast<std::size_t>(ch)], arg(ctx, 3), arg(ctx, 1), arg(ctx, 2));
    }
    output_blocking(rt, ctx, arg(ctx, 3) == 0 || (arg(ctx, 1) == 0 && arg(ctx, 2) == 0));
}

// (channel, volume, buffer)
void output_mono_volume_blocking(Runtime &rt, Context &ctx) {
    auto &all = channels(rt);
    const int ch = sarg(ctx, 0);
    if (ch >= 0 && ch < kChannels && all[static_cast<std::size_t>(ch)].reserved) {
        enqueue_pcm(rt, all[static_cast<std::size_t>(ch)], arg(ctx, 2), arg(ctx, 1), arg(ctx, 1));
    }
    output_blocking(rt, ctx, arg(ctx, 2) == 0 || arg(ctx, 1) == 0);
}

void AudioSetChannelDataLen(Runtime &rt, Context &ctx) {
    auto &all = channels(rt);
    const int ch = sarg(ctx, 0);
    if (ch >= 0 && ch < kChannels) all[static_cast<std::size_t>(ch)].samples = arg(ctx, 1);
    ret(ctx, 0);
}

void AudioGetChannelRestLength(Runtime &rt, Context &ctx) {
    auto &all = channels(rt);
    const int ch = sarg(ctx, 0);
    if (ch < 0 || ch >= kChannels) {
        ret(ctx, 0);
        return;
    }
    const auto &c = all[static_cast<std::size_t>(ch)];
    const std::uint64_t now = k(rt).now_us();
    ret(ctx, c.busy_until > now ? static_cast<std::uint32_t>((c.busy_until - now) * kSampleRate / 1'000'000u) : 0u);
}

void AudioZero(Runtime &, Context &ctx) { ret(ctx, 0); }

const HleFunction kFunctions[] = {
    {"sceAudio", 0x5EC81C55u, "sceAudioChReserve", &AudioChReserve},
    {"sceAudio", 0x6FC46853u, "sceAudioChRelease", &AudioChRelease},
    {"sceAudio", 0x13F592BCu, "sceAudioOutputPannedBlocking", &output_panned_blocking},
    {"sceAudio", 0x136CAF51u, "sceAudioOutputBlocking", &output_mono_volume_blocking},
    {"sceAudio", 0xCB2E439Eu, "sceAudioSetChannelDataLen", &AudioSetChannelDataLen},
    {"sceAudio", 0xB011922Fu, "sceAudioGetChannelRestLength", &AudioGetChannelRestLength},
    {"sceAudio", 0xE9D97901u, "sceAudioGetChannelRestLen", &AudioGetChannelRestLength},
    {"sceAudio", 0x95FD0C2Du, "sceAudioChangeChannelConfig", &AudioZero},
    {"sceAudio", 0xB7E1D8E7u, "sceAudioChangeChannelVolume", &AudioZero},
};

} // namespace

std::span<const HleFunction> media_functions() { return kFunctions; }

void audio_test_reserve(Runtime &rt, int channel, std::uint32_t block) {
    auto &c = channels(rt)[static_cast<std::size_t>(channel)];
    c = AudioChannel{};
    c.reserved = true;
    c.samples = block;
}

void audio_test_queue(Runtime &rt, int channel, const std::int16_t *stereo, std::size_t frames) {
    auto &c = channels(rt)[static_cast<std::size_t>(channel)];
    for (std::size_t i = 0; i < frames; ++i) c.queue.push_back({stereo[i * 2], stereo[i * 2 + 1]});
    while (c.queue.size() > kMaxQueuedFrames) c.queue.pop_front();
}

std::uint64_t audio_test_output(Runtime &rt, int channel, std::uint32_t block, std::uint64_t now, std::uint32_t thread, bool silent) {
    auto &c = channels(rt)[static_cast<std::size_t>(channel)];
    c.samples = block;
    const std::uint64_t until = output_returns_at(c, now, thread, silent, rt.state<AudioState>().smooth_music_changes);
    c.busy_until += static_cast<std::uint64_t>(block) * 1'000'000u / kSampleRate;
    return until;
}

std::size_t audio_test_queued(Runtime &rt, int channel) { return channels(rt)[static_cast<std::size_t>(channel)].queue.size(); }

} // namespace mhf::psp::hle

namespace mhf::psp {

void set_smooth_music_changes(Runtime &rt, bool on) { rt.state<hle::AudioState>().smooth_music_changes = on; }

std::size_t mix_audio(Runtime &rt, std::int16_t *out, std::size_t frames) {
    // Each channel is a real-time stream that the game fills in blocks (256 frames for the voice mixer, 2048 for
    // decoded music). A channel is only consumed once it holds two blocks, so the arrival jitter of its blocks never
    // reaches the output; when it runs dry it is paused and refills instead of clicking.
    //
    // A channel never keeps much more than that cushion (issue #148). The frontend asks for a few frames less than the time
    // that passed while the device's queue is full, so a device that plays a little slower than the system clock leaves
    // the difference here, and the sound fell further and further behind the picture. Beyond the cushion, a block and some
    // jitter, one frame in 256 is dropped (0.4 % faster, which no one hears) until the channel is back; far beyond it,
    // after a stall, the late part is dropped at once.
    constexpr std::uint32_t kDropEvery = 256;
    auto &channels = hle::channels(rt);
    for (std::size_t i = 0; i < frames; ++i) {
        std::int32_t left = 0, right = 0;
        for (auto &c : channels) {
            const std::size_t prebuffer = std::max<std::size_t>(2u * c.samples, 1024u);
            if (!c.primed && c.queue.size() >= prebuffer) c.primed = true;
            if (!c.primed) continue;
            const std::size_t behind = prebuffer + c.samples + 1024u, far_behind = behind + 4096u;
            if (c.queue.size() > far_behind) {
                c.queue.erase(c.queue.begin(), c.queue.end() - static_cast<std::ptrdiff_t>(behind));
            } else if (c.queue.size() > behind && ++c.since_drop >= kDropEvery) {
                c.since_drop = 0;
                c.queue.pop_front();
            }
            if (c.queue.empty()) {
                c.primed = false;
                continue;
            }
            const auto frame = c.queue.front();
            c.queue.pop_front();
            left += frame.left;
            right += frame.right;
        }
        out[i * 2] = static_cast<std::int16_t>(std::clamp(left, -32768, 32767));
        out[i * 2 + 1] = static_cast<std::int16_t>(std::clamp(right, -32768, 32767));
    }
    // Debugging: MHF_AUDIO_DUMP=<file> records the mixed output as raw 16-bit stereo at 44.1 kHz.
    static std::FILE *dump = [] {
        const char *path = std::getenv("MHF_AUDIO_DUMP");
        return path != nullptr ? std::fopen(path, "wb") : nullptr;
    }();
    if (dump != nullptr) {
        std::fwrite(out, sizeof(std::int16_t), frames * 2, dump);
        std::fflush(dump);
    }
    return frames;
}

} // namespace mhf::psp
