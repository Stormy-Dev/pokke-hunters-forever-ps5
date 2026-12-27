// Split screen: the same sound in several players' games is heard once (hle_sas.cpp, SharedSounds). Two runtimes play
// the same voice data at the same address, as the players' games do: only the louder copy reaches its game's output,
// the quieter one plays on silently; one game alone always hears its voices, and a sound that only one game plays (a
// different sound, or one started long after) is heard there.

#include "mhf/psp/runtime.hpp"

#include "check.hpp"

#include <chrono>
#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <memory>
#include <thread>

namespace {

constexpr std::uint32_t kCore = 0x08900000u;
constexpr std::uint32_t kVag = 0x08A00000u;
constexpr std::uint32_t kOtherVag = 0x08A10000u;
constexpr std::uint32_t kOut = 0x08B00000u;
constexpr std::uint32_t kGrain = 256;

void call(mhf::psp::Runtime &rt, std::uint32_t nid, std::initializer_list<std::uint32_t> args) {
    mhf::psp::Context ctx{};
    int r = 4;
    for (std::uint32_t a : args) ctx.gpr[r++] = a;
    const auto *function = rt.find_hle("sceSasCore", nid);
    MHF_CHECK(function != nullptr);
    if (function) function->handler(rt, ctx);
}

// A looping sound: VAG blocks of a loud square wave.
void write_sound(mhf::psp::Runtime &rt, std::uint32_t at) {
    for (std::uint32_t b = 0; b < 8; ++b) {
        rt.memory().store8(at + b * 16u, 0x00);           // shift 0, filter 0
        rt.memory().store8(at + b * 16u + 1u, b == 0 ? 0x06 : b == 7 ? 0x03 : 0x02); // loop start, loop, loop end
        for (std::uint32_t i = 2; i < 16; ++i) rt.memory().store8(at + b * 16u + i, (b & 1) ? 0x77 : 0x99);
    }
}

void set_up(mhf::psp::Runtime &rt) {
    call(rt, 0x42778A9Fu, {kCore, kGrain, 32, 0, 44100}); // __sceSasInit
    write_sound(rt, kVag);
    write_sound(rt, kOtherVag);
}

void start(mhf::psp::Runtime &rt, int voice, std::uint32_t vag, int volume) {
    call(rt, 0x99944089u, {kCore, static_cast<std::uint32_t>(voice), vag, 8 * 16, 1}); // SetVoice
    call(rt, 0x440CA7D8u, {kCore, static_cast<std::uint32_t>(voice), static_cast<std::uint32_t>(volume),
                           static_cast<std::uint32_t>(volume), 0, 0});                // SetVolume
    call(rt, 0xCBCD4F79u, {kCore, static_cast<std::uint32_t>(voice), 0x000F, 0x1FC0});  // SetSimpleADSR: fast attack
    call(rt, 0x76F01ACAu, {kCore, static_cast<std::uint32_t>(voice)});                  // KeyOn
}

// Mixes a few grains and tells how loud the last one was (the largest sample).
int loudness(mhf::psp::Runtime &rt) {
    int most = 0;
    for (int g = 0; g < 4; ++g) {
        call(rt, 0xA3589D81u, {kCore, kOut}); // __sceSasCore
        most = 0;
        for (std::uint32_t i = 0; i < kGrain * 2u; ++i) {
            const int s = static_cast<std::int16_t>(rt.memory().load16(kOut + i * 2u));
            most = std::max(most, s < 0 ? -s : s);
        }
    }
    return most;
}

} // namespace

int main() {
    mhf::psp::RuntimeOptions options;
    // One game alone hears its sound.
    {
        mhf::psp::Runtime alone(options);
        set_up(alone);
        start(alone, 0, kVag, 0x0800);
        const int heard = loudness(alone);
        std::printf("alone: %d\n", heard);
        MHF_CHECK(heard > 1000);
    }
    // Two games, the same sound: the louder copy is heard, the quieter is silent.
    {
        mhf::psp::Runtime near(options), far(options);
        set_up(near);
        set_up(far);
        start(near, 0, kVag, 0x1000);
        start(far, 3, kVag, 0x0400);
        const int n = loudness(near), f = loudness(far);
        std::printf("same sound: louder game %d, quieter game %d\n", n, f);
        MHF_CHECK(n > 1000);
        MHF_CHECK(f == 0);
        // A different sound in the quieter game is heard there.
        start(far, 4, kOtherVag, 0x0400);
        loudness(near);
        const int other = loudness(far);
        std::printf("another sound in the quieter game: %d\n", other);
        MHF_CHECK(other > 100);
    }
    const auto forget = [] { std::this_thread::sleep_for(std::chrono::milliseconds(400)); }; // past kGone: ended games' copies
    forget();
    // A sound that loops (all of these do) and was silenced is heard again when the louder game stops playing it, turns
    // it down to nothing or ends: it would otherwise be heard nowhere.
    for (const int how : {0, 1, 2}) {
        auto near = std::make_unique<mhf::psp::Runtime>(options);
        mhf::psp::Runtime far(options);
        set_up(*near);
        set_up(far);
        start(*near, 0, kVag, 0x1000);
        start(far, 3, kVag, 0x0400);
        loudness(*near);
        MHF_CHECK(loudness(far) == 0);
        if (how == 0) {
            call(*near, 0xCBCD4F79u, {kCore, 0, 0x000F, 0x0000}); // SetSimpleADSR: the fastest release
            call(*near, 0xA0CF2FA4u, {kCore, 0});                 // KeyOff
            for (int i = 0; i < 50 && loudness(*near) != 0; ++i) {}
        } else if (how == 1) {
            call(*near, 0x440CA7D8u, {kCore, 0, 0, 0, 0, 0}); // SetVolume
        } else {
            near.reset();
            forget();
        }
        if (near) loudness(*near);
        const int again = loudness(far);
        std::printf("the louder copy gone (%d): %d\n", how, again);
        MHF_CHECK(again > 100);
        near.reset();
        forget();
    }
    // The louder game's player has the sounds at none, or low: the other's is heard.
    for (const int volume : {0, 10}) {
        mhf::psp::Runtime near(options), far(options);
        set_up(near);
        set_up(far);
        near.set_volumes(100, volume);
        start(near, 0, kVag, 0x1000);
        start(far, 3, kVag, 0x0800);
        loudness(near);
        const int f = loudness(far);
        std::printf("the louder game at volume %d: the other %d\n", volume, f);
        MHF_CHECK(f > 1000);
    }
    forget();
    // A voice without a loop, tried by the second player half a second after the first, as loud: its own, heard too.
    {
        mhf::psp::Runtime first(options), second(options);
        for (mhf::psp::Runtime *rt : {&first, &second}) {
            set_up(*rt);
            for (std::uint32_t b = 0; b < 0x800; ++b) {
                rt->memory().store8(kOtherVag + b * 16u, 0x00);
                rt->memory().store8(kOtherVag + b * 16u + 1u, 0x02);
                for (std::uint32_t i = 2; i < 16; ++i) rt->memory().store8(kOtherVag + b * 16u + i, (b & 1) ? 0x77 : 0x99);
            }
        }
        const auto say = [](mhf::psp::Runtime &rt, std::uint32_t voice) {
            call(rt, 0x99944089u, {kCore, voice, kOtherVag, 0x800 * 16, 0});
            call(rt, 0x440CA7D8u, {kCore, voice, 0x0800, 0x0800, 0, 0});
            call(rt, 0xCBCD4F79u, {kCore, voice, 0x000F, 0x1FC0});
            call(rt, 0x76F01ACAu, {kCore, voice});
        };
        say(first, 0);
        for (int i = 0; i < 5; ++i) {
            loudness(first);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        say(second, 0);
        MHF_CHECK(loudness(first) > 1000);
        const int own = loudness(second);
        std::printf("the second player's own voice: %d\n", own);
        MHF_CHECK(own > 1000);
    }
    forget();
    // The same sound equally loud in two games (the world around them): the first is heard, one a moment later is not.
    {
        mhf::psp::Runtime first(options), second(options);
        set_up(first);
        set_up(second);
        start(first, 0, kVag, 0x0800);
        const int a = loudness(first);
        start(second, 1, kVag, 0x0800);
        loudness(first);
        const int b = loudness(second);
        std::printf("world sound: first game %d, second game %d\n", a, b);
        MHF_CHECK(a > 1000);
        MHF_CHECK(b == 0);
    }
    forget();
    // The same, long after the first and with the second player's sounds at half: still one sound.
    {
        mhf::psp::Runtime first(options), second(options);
        set_up(first);
        set_up(second);
        second.set_volumes(100, 50);
        start(first, 0, kVag, 0x0800);
        for (int i = 0; i < 5; ++i) {
            loudness(first);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        start(second, 1, kVag, 0x0800);
        loudness(first);
        const int b = loudness(second);
        std::printf("world sound, the second game at half volume: %d\n", b);
        MHF_CHECK(b == 0);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(3200)); // past kAround: those copies are forgotten
    // A sound one game starts long after the other's ended copy: heard in both (no copy plays elsewhere any more).
    {
        mhf::psp::Runtime first(options);
        set_up(first);
        start(first, 0, kVag, 0x1000);
        loudness(first);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    {
        mhf::psp::Runtime later(options);
        set_up(later);
        start(later, 0, kVag, 0x0400);
        const int heard = loudness(later);
        std::printf("after the other game is gone: %d\n", heard);
        MHF_CHECK(heard > 100);
    }
    return mhf::test::finish("sas_shared");
}
