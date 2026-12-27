// sceSasCore: the PSP's software voice mixer (docs/05-runtime-hle.md §7).
//
// Each call to __sceSasCore mixes one "grain" (usually 256 stereo frames at 44.1 kHz) of every playing voice into a
// guest buffer, which the game then sends to sceAudio. A voice plays PSP ADPCM ("VAG") data at a pitch (0x1000 =
// 44.1 kHz), shaped by an SPU-style ADSR envelope and scaled by per-channel volumes (0x1000 = unity).
//
// Behaviour follows the documented SPU/SAS semantics (envelope rate encoding, VAG block flags); rates and edge cases
// were cross-checked against PPSSPP's implementation (GPL-2.0-or-later). Not implemented yet: reverb (the effect
// send is dropped), PCM and noise voices, ATRAC voices.

#include "hle.hpp"
#include "shared_music.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <cstdlib>
#include <mutex>
#include <cstdint>
#include <cstdio>
#include <unordered_map>
#include <vector>

namespace mhf::psp::hle {

namespace {

constexpr int kMaxVoices = 32;
constexpr std::int64_t kEnvelopeMax = 0x40000000;

constexpr std::uint32_t kErrorInvalidVoice = 0x80420010u;
constexpr std::uint32_t kErrorInvalidSize = 0x8042001Au;
constexpr std::uint32_t kErrorInvalidPitch = 0x80420011u;
constexpr std::uint32_t kErrorInvalidVolume = 0x80420018u;

// ------------------------------------------------------------------ VAG (PSP ADPCM) decoding

class VagDecoder {
public:
    void start(std::uint32_t address, std::uint32_t size, bool loop) {
        data_ = address;
        blocks_ = size / 16u;
        loop_ = loop;
        restart();
    }
    void restart() {
        block_ = 0;
        loop_start_ = 0;
        index_ = 28;
        s1_ = s2_ = 0;
        end_ = blocks_ == 0;
        loop_next_ = false;
    }
    bool ended() const { return end_; }

    std::int16_t next(psprecomp::GuestMemory &mem) {
        if (index_ >= 28) {
            decode_block(mem);
            if (end_) return 0;
        }
        return samples_[index_++];
    }

private:
    void decode_block(psprecomp::GuestMemory &mem) {
        if (loop_next_) {
            loop_next_ = false;
            block_ = loop_start_;
        }
        if (block_ >= blocks_) {
            end_ = true;
            return;
        }
        const std::uint32_t at = data_ + block_ * 16u;
        const std::uint8_t header = mem.load8(at);
        const std::uint8_t flags = mem.load8(at + 1u);
        if (flags == 7) { // end of data, this block is not played
            end_ = true;
            return;
        }
        if (flags == 6) loop_start_ = block_;
        if (flags == 3 && loop_) loop_next_ = true;
        static constexpr int kCoefficients[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};
        const int shift = header & 0x0F;
        const int predictor = std::min(header >> 4, 4);
        const int c0 = kCoefficients[predictor][0], c1 = kCoefficients[predictor][1];
        for (int i = 0; i < 14; ++i) {
            const std::uint8_t byte = mem.load8(at + 2u + static_cast<std::uint32_t>(i));
            for (int half = 0; half < 2; ++half) {
                const int nibble = half == 0 ? (byte & 0x0F) : (byte >> 4);
                int sample = static_cast<std::int16_t>(static_cast<std::uint16_t>(nibble << 12)) >> shift;
                sample += (s1_ * c0 + s2_ * c1) >> 6;
                sample = std::clamp(sample, -32768, 32767);
                s2_ = s1_;
                s1_ = sample;
                samples_[static_cast<std::size_t>(i * 2 + half)] = static_cast<std::int16_t>(sample);
            }
        }
        index_ = 0;
        ++block_;
    }

    std::uint32_t data_{}, blocks_{}, block_{}, loop_start_{};
    bool loop_{}, loop_next_{}, end_{true};
    int s1_{}, s2_{};
    std::array<std::int16_t, 28> samples_{};
    int index_{28};
};

// ------------------------------------------------------------------ ADSR envelope

enum class Curve { LinearIncrease, LinearDecrease, LinearBent, ExponentDecrease };

int simple_rate(int n) {
    n &= 0x7F;
    if (n == 0x7F) return 0;
    const int rate = ((7 - (n & 3)) << 26) >> (n >> 2);
    return rate == 0 ? 1 : rate;
}

int exponent_rate(int n) {
    n &= 0x7F;
    if (n == 0x7F) return 0;
    const int rate = ((7 - (n & 3)) << 24) >> (n >> 2);
    return rate == 0 ? 1 : rate;
}

struct Envelope {
    enum class State { Off, Attack, Decay, Sustain, Release };

    int attack_rate{}, decay_rate{}, sustain_rate{}, release_rate{};
    Curve attack_curve{Curve::LinearIncrease}, sustain_curve{Curve::LinearDecrease},
        release_curve{Curve::LinearDecrease};
    std::int64_t sustain_level{};
    State state{State::Off};
    std::int64_t height{};

    void set_simple(std::uint32_t env1, std::uint32_t env2) {
        attack_rate = simple_rate(static_cast<int>(env1 >> 8));
        attack_curve = (env1 & 0x8000u) != 0 ? Curve::LinearBent : Curve::LinearIncrease;
        const int decay = static_cast<int>((env1 >> 4) & 0xFu);
        decay_rate = decay == 0 ? 0x7FFFFFFF : static_cast<int>(0x80000000u >> decay);
        sustain_level = static_cast<std::int64_t>((env1 & 0xFu) + 1u) << 26;
        switch ((env2 >> 13) & 7u) {
        case 0: sustain_curve = Curve::LinearIncrease; break;
        case 4: sustain_curve = Curve::LinearBent; break;
        case 6: sustain_curve = Curve::ExponentDecrease; break;
        default: sustain_curve = Curve::LinearDecrease; break;
        }
        sustain_rate = sustain_curve == Curve::ExponentDecrease ? exponent_rate(static_cast<int>(env2 >> 6))
                                                                : simple_rate(static_cast<int>(env2 >> 6));
        release_curve = (env2 & 0x20u) != 0 ? Curve::ExponentDecrease : Curve::LinearDecrease;
        const int release = static_cast<int>(env2 & 0x1Fu);
        if (release == 31) {
            release_rate = 0;
        } else if (release_curve == Curve::LinearDecrease) {
            release_rate = release == 30 ? 0x40000000 : release == 29 ? 1 : (0x10000000 >> release);
        } else {
            release_rate = release == 0 ? 0x7FFFFFFF : static_cast<int>(0x80000000u >> release);
        }
    }

    void walk(Curve curve, int rate) {
        switch (curve) {
        case Curve::LinearIncrease: height += rate; break;
        case Curve::LinearDecrease: height -= rate; break;
        case Curve::LinearBent: height += height <= kEnvelopeMax * 3 / 4 ? rate : rate / 4; break;
        case Curve::ExponentDecrease: height -= (height * static_cast<std::int64_t>(rate)) >> 32; break;
        }
    }

    void key_on() {
        state = State::Attack;
        height = 0;
    }
    void key_off() {
        if (state != State::Off) state = State::Release;
    }

    // Advances one sample.
    void step() {
        switch (state) {
        case State::Off: return;
        case State::Attack:
            walk(attack_curve, attack_rate);
            if (height >= kEnvelopeMax) {
                height = kEnvelopeMax;
                state = State::Decay;
            }
            break;
        case State::Decay:
            walk(Curve::ExponentDecrease, decay_rate);
            if (height <= sustain_level) {
                height = sustain_level;
                state = State::Sustain;
            }
            break;
        case State::Sustain:
            walk(sustain_curve, sustain_rate);
            if (height <= 0) {
                height = 0;
                state = State::Release;
            }
            break;
        case State::Release:
            walk(release_curve, release_rate);
            if (height <= 0 || release_rate == 0x40000000) {
                height = 0;
                state = State::Off;
            }
            break;
        }
        height = std::clamp<std::int64_t>(height, 0, kEnvelopeMax);
    }
};

// ------------------------------------------------------------------ voices and the core

struct Voice {
    std::uint32_t vag{}, size{};
    bool loop{};
    bool playing{};
    int pitch{0x1000};
    int left{}, right{}, effect_left{}, effect_right{};
    Envelope envelope;
    VagDecoder decoder;
    // Resampling: the two samples around the playback position and the 12-bit fraction between them.
    int previous{}, current{};
    std::uint32_t fraction{};
    // When the voice was keyed on (seconds, steady clock), and whether another player's game plays the same sound.
    double started{};
    int loudness{}; // both channels' volumes as it starts (its first grain: games set them after the key-on, too)
    bool elsewhere{};
    bool counted{}, counted_elsewhere{};
    bool music{}; // one side of a piece of music (is_music)
};

struct SasCore {
    std::uint32_t grain{256};
    std::uint32_t voices{kMaxVoices};
    std::uint32_t output_mode{};
    std::array<Voice, kMaxVoices> voice{};
    std::vector<std::int32_t> mix;
};

// The game's voice mixers by the guest address of their work area: each console has its own (two runtimes running the
// same game use the same addresses).
struct SasCores {
    std::unordered_map<std::uint32_t, SasCore> cores;
};

SasCore &core(Runtime &rt, Context &ctx) { return rt.state<SasCores>().cores[arg(ctx, 0)]; }

double seconds_now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Split screen: every player's game plays the sounds of its world, the monster's roar, the village around it, each
// hunter's weapon, so each sound came out of the speakers once per player. The games load the same sound data at the
// same addresses, so voices that play the same data in two games at the same time are the same sound, and only one
// copy is heard: the others play on silently, so that the games see no difference. One game alone is never changed.
// Two copies are the same sound while both play and they started within kSameSound of each other (the other games hear
// of a hunter's swing a few frames later), or while both loop equally loud (the world around them: the games' villages
// run on their own, a second apart). Not one without a loop: a voice the second player tries a moment after the first is
// the second's own, and was never heard. Of those the loudest is heard (the hunter's own swing in its own
// game, the monster where it is nearest), then the first started; a copy is only silenced by one that is heard, so
// every sound is heard once. A silenced copy stays silent to its end, but a looping one (a waterfall, a fire) has none: it
// is heard again once no other game plays the sound any more (its hunter left the area or the game) or plays it at none.
// How loud is what the players hear, each one's sound volume included; a game with it at none takes no part.
// MHF_SAS_SHARED=0 keeps every copy (and still counts them, with MHF_AUDIO_LOG; MHF_AUDIO_LOG=2 names each sound).
class SharedSounds {
public:
    static constexpr double kSameSound = 0.25;
    static constexpr double kGone = 0.3; // a game that has not mixed for that long has stopped
    struct Copy {
        const void *game{}, *core{};
        int slot{};
        std::uint32_t vag{}, size{};
        double started{}, seen{};
        int loudness{}; // as it started
        bool silent{};
        bool loop{};
        int volume{}; // now
        int in_game{}; // as it started, before the player's sound volume
    };
    // Records this game's voice (silent: already silenced) and tells whether it is to be silent from now on.
    bool silenced(Copy copy) {
        std::lock_guard lock(mutex_);
        Copy *mine = nullptr;
        bool heard_elsewhere = false;
        for (Copy &c : copies_) {
            if (c.game == copy.game && c.core == copy.core && c.slot == copy.slot) {
                mine = &c;
                continue;
            }
            heard_elsewhere = heard_elsewhere || (c.game != copy.game && !c.silent && c.volume > 0 && c.vag == copy.vag && c.size == copy.size);
            if (copy.silent || c.silent || c.game == copy.game || c.vag != copy.vag || c.size != copy.size) continue;
            const bool same = (c.loop && copy.loop && c.in_game == copy.in_game) || std::abs(c.started - copy.started) <= kSameSound;
            if (same && better(c, copy)) copy.silent = true;
        }
        if (copy.silent && copy.loop && !heard_elsewhere) copy.silent = false;
        if (mine != nullptr) *mine = copy;
        else copies_.push_back(copy);
        return copy.silent;
    }
    void stopped(const void *game, const void *core, int slot) {
        std::lock_guard lock(mutex_);
        std::erase_if(copies_, [&](const Copy &c) { return c.game == game && c.core == core && c.slot == slot; });
    }
    void forget_old(double now) {
        std::lock_guard lock(mutex_);
        std::erase_if(copies_, [&](const Copy &c) { return now - c.seen > kGone; });
    }

private:
    static bool better(const Copy &a, const Copy &b) {
        if (a.loudness != b.loudness) return a.loudness > b.loudness;
        if (a.started != b.started) return a.started < b.started;
        return std::less<const void *>{}(a.game, b.game);
    }
    std::mutex mutex_;
    std::vector<Copy> copies_;
};

SharedSounds &shared_sounds() {
    static SharedSounds sounds;
    return sounds;
}

Voice *voice(Runtime &rt, Context &ctx) {
    const int n = sarg(ctx, 1);
    if (n < 0 || n >= kMaxVoices) return nullptr;
    return &core(rt, ctx).voice[static_cast<std::size_t>(n)];
}

// __sceSasInit(core, grainSamples, maxVoices, outputMode, sampleRate)
void SasInit(Runtime &rt, Context &ctx) {
    SasCore &c = core(rt, ctx);
    c = SasCore{};
    c.grain = std::clamp<std::uint32_t>(arg(ctx, 1), 0x40, 0x800);
    c.voices = std::clamp<std::uint32_t>(arg(ctx, 2), 1, kMaxVoices);
    c.output_mode = arg(ctx, 3);
    ret(ctx, 0);
}

// __sceSasSetVoice(core, voice, vagAddress, size, loop)
void SasSetVoice(Runtime &rt, Context &ctx) {
    Voice *v = voice(rt, ctx);
    if (v == nullptr) {
        ret(ctx, kErrorInvalidVoice);
        return;
    }
    const std::uint32_t size = arg(ctx, 3);
    if (size == 0 || (size & 0xFu) != 0 || (arg(ctx, 4) & ~1u) != 0) {
        ret(ctx, kErrorInvalidSize);
        return;
    }
    v->vag = arg(ctx, 2);
    v->size = size;
    v->loop = arg(ctx, 4) != 0;
    ret(ctx, 0);
}

void SasSetPitch(Runtime &rt, Context &ctx) {
    Voice *v = voice(rt, ctx);
    if (v == nullptr) {
        ret(ctx, kErrorInvalidVoice);
        return;
    }
    const int pitch = sarg(ctx, 2);
    if (pitch < 1 || pitch > 0x4000) {
        ret(ctx, kErrorInvalidPitch);
        return;
    }
    v->pitch = pitch;
    ret(ctx, 0);
}

// __sceSasSetVolume(core, voice, left, right, effectLeft, effectRight)
void SasSetVolume(Runtime &rt, Context &ctx) {
    Voice *v = voice(rt, ctx);
    if (v == nullptr) {
        ret(ctx, kErrorInvalidVoice);
        return;
    }
    for (unsigned i = 2; i <= 5; ++i) {
        const int volume = sarg(ctx, i);
        if (volume < -0x1000 || volume > 0x1000) {
            ret(ctx, kErrorInvalidVolume);
            return;
        }
    }
    v->left = sarg(ctx, 2);
    v->right = sarg(ctx, 3);
    v->effect_left = sarg(ctx, 4);
    v->effect_right = sarg(ctx, 5);
    ret(ctx, 0);
}

void SasSetSimpleADSR(Runtime &rt, Context &ctx) {
    Voice *v = voice(rt, ctx);
    if (v == nullptr) {
        ret(ctx, kErrorInvalidVoice);
        return;
    }
    v->envelope.set_simple(arg(ctx, 2), arg(ctx, 3));
    ret(ctx, 0);
}

void SasSetKeyOn(Runtime &rt, Context &ctx) {
    Voice *v = voice(rt, ctx);
    if (v == nullptr) {
        ret(ctx, kErrorInvalidVoice);
        return;
    }
    v->decoder.start(v->vag, v->size, v->loop);
    v->envelope.key_on();
    v->previous = v->current = 0;
    v->fraction = 0;
    v->playing = v->vag != 0;
    v->started = seconds_now();
    v->elsewhere = v->counted = v->counted_elsewhere = false;
    ret(ctx, 0);
}

void SasSetKeyOff(Runtime &rt, Context &ctx) {
    Voice *v = voice(rt, ctx);
    if (v == nullptr) {
        ret(ctx, kErrorInvalidVoice);
        return;
    }
    v->envelope.key_off();
    ret(ctx, 0);
}

// Bit n set: voice n is not playing.
void SasGetEndFlag(Runtime &rt, Context &ctx) {
    const SasCore &c = core(rt, ctx);
    std::uint32_t flags = 0;
    for (int i = 0; i < kMaxVoices; ++i) {
        if (!c.voice[static_cast<std::size_t>(i)].playing) flags |= 1u << i;
    }
    ret(ctx, flags);
}

void SasGetOutputmode(Runtime &rt, Context &ctx) { ret(ctx, core(rt, ctx).output_mode); }

// Reverb is not mixed yet: accept its settings.
void SasReverbZero(Runtime &, Context &ctx) { ret(ctx, 0); }

// The menus' music comes from the voice mixer, among the sounds: a long stereo recording, two voices started together
// whose data lie one after the other. A hunter's voice, a click or a cry is one voice, or short (measured in MHFU's menus
// 2026-12-24: music 82 and 220 KB a side, the longest other pair 26 KB).
bool is_music(const SasCore &c, const Voice &v) {
    if (v.size < 0x10000u) return false;
    for (const Voice &o : c.voice) {
        if (&o != &v && o.playing && o.size == v.size && std::abs(o.started - v.started) < 0.05 &&
            (o.vag == v.vag + v.size || v.vag == o.vag + o.size)) {
            return true;
        }
    }
    return false;
}

// `gain` in 4096ths: 4096 plays the voice as the game set it.
void mix_voice(psprecomp::GuestMemory &mem, Voice &v, std::vector<std::int32_t> &mix, std::uint32_t frames, int gain) {
    const int left = gain == 4096 ? v.left : v.left * gain / 4096, right = gain == 4096 ? v.right : v.right * gain / 4096;
    for (std::uint32_t i = 0; i < frames; ++i) {
        v.fraction += static_cast<std::uint32_t>(v.pitch);
        while (v.fraction >= 0x1000u) {
            v.fraction -= 0x1000u;
            v.previous = v.current;
            v.current = v.decoder.next(mem);
        }
        int sample = v.previous + (((v.current - v.previous) * static_cast<int>(v.fraction)) >> 12);
        sample = static_cast<int>((static_cast<std::int64_t>(sample) * v.envelope.height) >> 30);
        v.envelope.step();
        if (gain != 0) {
            mix[i * 2u] += (sample * left) >> 12;
            mix[i * 2u + 1u] += (sample * right) >> 12;
        }
        if (v.envelope.state == Envelope::State::Off || v.decoder.ended()) {
            v.playing = false;
            v.envelope.state = Envelope::State::Off;
            return;
        }
    }
}

// __sceSasCore(core, out): mixes one grain of stereo 16-bit samples.
void SasCoreMix(Runtime &rt, Context &ctx) {
    SasCore &c = core(rt, ctx);
    const std::uint32_t out = arg(ctx, 1);
    c.mix.assign(static_cast<std::size_t>(c.grain) * 2u, 0);
    auto &mem = rt.memory();
    static const bool share = !(std::getenv("MHF_SAS_SHARED") && std::atoi(std::getenv("MHF_SAS_SHARED")) == 0);
    static const bool log = std::getenv("MHF_AUDIO_LOG") != nullptr;
    struct Count { double since{}; int starts{}, elsewhere{}; };
    thread_local Count count;
    SharedSounds &sounds = shared_sounds();
    const double now = seconds_now();
    sounds.forget_old(now);
    const int volume = std::clamp(rt.options().sfx_volume, 0, 100); // the player's preference (100 = unchanged)
    int music_gain = -1;
    for (std::uint32_t i = 0; i < c.voices; ++i) {
        Voice &v = c.voice[i];
        if (!v.playing) continue;
        if (!v.counted) {
            v.loudness = std::abs(v.left) + std::abs(v.right);
            v.music = rt.sas_plays_music() && is_music(c, v);
        }
        if (v.music) { // the menus' music: one game's, at the player's music volume; the sounds beside it are not touched
            if (music_gain < 0) {
                const float shared = rt.options().music_volume <= 0 ? 0.0f : shared_music().background(&rt, rt.options().player, music_rank(rt), now);
                music_gain = static_cast<int>(shared * 40.96f * static_cast<float>(std::clamp(rt.options().music_volume, 0, 100)) + 0.5f);
            }
            if (log && !v.counted)
                std::fprintf(stderr, "[sas %s] music: %08x+%x%s\n", rt.options().log_tag.c_str(), v.vag, v.size, v.loop ? ", loops" : "");
            v.counted = true;
            mix_voice(mem, v, c.mix, c.grain, music_gain);
            continue;
        }
        if (volume > 0) {
            v.elsewhere = sounds.silenced({&rt, &c, static_cast<int>(i), v.vag, v.size, v.started, now, v.loudness * volume / 100, v.elsewhere,
                                           v.loop, (std::abs(v.left) + std::abs(v.right)) * volume / 100, v.loudness});
        } else {
            sounds.stopped(&rt, &c, static_cast<int>(i));
        }
        if (!v.counted) {
            v.counted = true;
            ++count.starts;
            static const bool each = log && std::atoi(std::getenv("MHF_AUDIO_LOG")) >= 2;
            if (each)
                std::fprintf(stderr, "[sas %s] %.2f s voice %u: %08x+%x loudness %d%s\n", rt.options().log_tag.c_str(),
                             std::fmod(v.started, 1000.0), i, v.vag, v.size, v.loudness,
                             v.elsewhere ? " (louder elsewhere)" : "");
        }
        if (v.elsewhere && !v.counted_elsewhere) {
            v.counted_elsewhere = true;
            ++count.elsewhere;
        }
        mix_voice(mem, v, c.mix, c.grain, share && v.elsewhere ? 0 : 4096 * volume / 100);
        if (!v.playing) sounds.stopped(&rt, &c, static_cast<int>(i));
    }
    if (log && now - count.since >= 10.0) {
        if (count.since > 0)
            std::fprintf(stderr, "[sas %s] %d sounds started, %d of them louder in another game%s\n", rt.options().log_tag.c_str(),
                         count.starts, count.elsewhere, share ? " (heard once)" : "");
        count = Count{now, 0, 0};
    }
    for (std::uint32_t i = 0; i < c.grain * 2u; ++i) {
        mem.store16(out + i * 2u, static_cast<std::uint16_t>(static_cast<std::int16_t>(std::clamp(c.mix[i], -32768, 32767))));
    }
    if (std::getenv("MHF_AUDIO_LOG") != nullptr) {
        std::vector<std::int16_t> probe(c.grain * 2u);
        for (std::size_t i = 0; i < probe.size(); ++i) probe[i] = static_cast<std::int16_t>(mem.load16(out + static_cast<std::uint32_t>(i) * 2u));
        audio_probe(rt, "sas", probe.data(), probe.size(), volume);
    }
    ret(ctx, 0);
}

const HleFunction kFunctions[] = {
    {"sceSasCore", 0x42778A9Fu, "__sceSasInit", &SasInit},
    {"sceSasCore", 0xA3589D81u, "__sceSasCore", &SasCoreMix},
    {"sceSasCore", 0x68A46B95u, "__sceSasGetEndFlag", &SasGetEndFlag},
    {"sceSasCore", 0xE175EF66u, "__sceSasGetOutputmode", &SasGetOutputmode},
    {"sceSasCore", 0x99944089u, "__sceSasSetVoice", &SasSetVoice},
    {"sceSasCore", 0xAD84D37Fu, "__sceSasSetPitch", &SasSetPitch},
    {"sceSasCore", 0x440CA7D8u, "__sceSasSetVolume", &SasSetVolume},
    {"sceSasCore", 0xCBCD4F79u, "__sceSasSetSimpleADSR", &SasSetSimpleADSR},
    {"sceSasCore", 0x76F01ACAu, "__sceSasSetKeyOn", &SasSetKeyOn},
    {"sceSasCore", 0xA0CF2FA4u, "__sceSasSetKeyOff", &SasSetKeyOff},
    {"sceSasCore", 0x267A6DD2u, "__sceSasRevParam", &SasReverbZero},
    {"sceSasCore", 0x33D4AB37u, "__sceSasRevType", &SasReverbZero},
    {"sceSasCore", 0xD5A229C9u, "__sceSasRevEVOL", &SasReverbZero},
    {"sceSasCore", 0xF983B186u, "__sceSasRevVON", &SasReverbZero},
};

} // namespace

std::span<const HleFunction> sas_functions() { return kFunctions; }

} // namespace mhf::psp::hle
