// Split screen: whose music is heard (shared_music.hpp), and the menus' music among the voice mixer's sounds
// (hle_sas.cpp, is_music): the second player's game is silent only in its background music, never in its sounds.

#include "mhf/psp/runtime.hpp"
#include "shared_music.hpp"

#include "check.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <thread>

namespace {

using mhf::psp::hle::MusicRank;
using mhf::psp::hle::SharedMusic;

constexpr std::uint32_t kCore = 0x08900000u, kVag = 0x08A00000u, kOut = 0x08B00000u, kSide = 0x10000u;

void call(mhf::psp::Runtime &rt, std::uint32_t nid, std::initializer_list<std::uint32_t> args) {
    mhf::psp::Context ctx{};
    int r = 4;
    for (std::uint32_t a : args) ctx.gpr[r++] = a;
    const auto *function = rt.find_hle("sceSasCore", nid);
    MHF_CHECK(function != nullptr);
    if (function) function->handler(rt, ctx);
}

void set_up(mhf::psp::Runtime &rt) {
    call(rt, 0x42778A9Fu, {kCore, 256, 32, 0, 44100});
    for (std::uint32_t at = 0; at < 3 * kSide; at += 16) { // a loud square wave
        rt.memory().store8(kVag + at, 0);
        rt.memory().store8(kVag + at + 1, 2);
        for (std::uint32_t i = 2; i < 16; ++i) rt.memory().store8(kVag + at + i, (at & 16) != 0 ? 0x77 : 0x99);
    }
}

void start(mhf::psp::Runtime &rt, std::uint32_t voice, std::uint32_t vag, std::uint32_t size, std::uint32_t volume) {
    call(rt, 0x99944089u, {kCore, voice, vag, size, 0});
    call(rt, 0x440CA7D8u, {kCore, voice, volume, volume, 0, 0});
    call(rt, 0xCBCD4F79u, {kCore, voice, 0x000F, 0x1FC0});
    call(rt, 0x76F01ACAu, {kCore, voice});
}

int loudness(mhf::psp::Runtime &rt) {
    int most = 0;
    for (int g = 0; g < 4; ++g) {
        call(rt, 0xA3589D81u, {kCore, kOut});
        most = 0;
        for (std::uint32_t i = 0; i < 512; ++i) most = std::max(most, std::abs(static_cast<int>(static_cast<std::int16_t>(rt.memory().load16(kOut + i * 2)))));
    }
    return most;
}

void rules() {
    const int a = 0, b = 0;
    const void *one = &a, *two = &b;
    SharedMusic m;
    double t = 100.0;
    const auto pass = [&](double seconds, bool first, bool second, float &g1, float &g2) {
        for (const double end = t + seconds; t < end; t += 0.05) {
            if (first) g1 = m.background(one, 0, MusicRank::village, t);
            if (second) g2 = m.background(two, 1, MusicRank::village, t);
        }
    };
    float g1 = -1, g2 = -1;
    pass(1, true, false, g1, g2); // alone: as it is
    MHF_CHECK(g1 == 1.0f);
    pass(1, true, true, g1, g2); // the second has music too: the first's is heard
    MHF_CHECK(g1 == 1.0f && g2 == 0.0f);
    pass(2, false, true, g1, g2); // the first loads for a moment: no change
    MHF_CHECK(g2 == 0.0f);
    pass(3, false, true, g1, g2); // it has none for longer: the second's comes
    MHF_CHECK(g2 == 1.0f);
    pass(2, true, true, g1, g2); // and goes on when the first's is back: no jump back
    MHF_CHECK(g1 == 0.0f && g2 == 1.0f);
    pass(4, true, false, g1, g2);
    MHF_CHECK(g1 == 1.0f);

    // The second cooks meat: heard at once, over the first's music, which is turned down for it and comes back.
    const int cooking = 0, fanfare1 = 0, fanfare2 = 0;
    for (int i = 0; i < 40; ++i, t += 0.05) {
        MHF_CHECK(m.piece(two, &cooking, 7, true, t));
        g1 = m.background(one, 0, MusicRank::village, t);
    }
    MHF_CHECK(g1 == SharedMusic::kUnder);
    m.ended(two, &cooking);
    pass(2, true, false, g1, g2);
    MHF_CHECK(g1 == 1.0f);
    // The quest is won in both games, a moment apart: one fanfare. Later the second's own is heard.
    MHF_CHECK(m.piece(one, &fanfare1, 9, false, t));
    MHF_CHECK(!m.piece(two, &fanfare2, 9, false, t + 0.5));
    MHF_CHECK(!m.piece(two, &fanfare2, 9, false, t + 5.0)); // to its end
    m.ended(two, &fanfare2);
    MHF_CHECK(m.piece(two, &fanfare2, 9, false, t + 20.0));

    // Both cook, two seconds apart: once, and the second's goes on when the first has done.
    t += 40.0;
    const int meat1 = 0, meat2 = 0;
    for (int i = 0; i < 80; ++i, t += 0.05) {
        MHF_CHECK(m.piece(one, &meat1, 7, true, t));
        if (i >= 40) MHF_CHECK(!m.piece(two, &meat2, 7, true, t));
    }
    m.ended(one, &meat1);
    MHF_CHECK(m.piece(two, &meat2, 7, true, t));
    // The first gives up at once, the second starts a moment later: heard.
    t += 40.0;
    MHF_CHECK(m.piece(one, &meat1, 7, true, t));
    m.ended(one, &meat1);
    MHF_CHECK(m.piece(two, &meat2, 7, true, t + 1.0));
}

// Whose music goes first: a scene, a quest, a film, the village, the menus.
void ranks() {
    const int a = 0, b = 0;
    const void *one = &a, *two = &b;
    SharedMusic m;
    double t = 100.0;
    float g1 = -1, g2 = -1;
    constexpr int kNone = -1;
    const auto pass = [&](double seconds, int first, int second, std::uint64_t key1 = 0, std::uint64_t key2 = 0) {
        g1 = g2 = -1;
        for (const double end = t + seconds; t < end; t += 0.05) {
            if (first != kNone) g1 = m.background(one, 0, static_cast<MusicRank>(first), t, key1);
            if (second != kNone) g2 = m.background(two, 1, static_cast<MusicRank>(second), t, key2);
        }
    };
    const int menus = static_cast<int>(MusicRank::menus), village = static_cast<int>(MusicRank::village), film = static_cast<int>(MusicRank::film),
              quest = static_cast<int>(MusicRank::quest), scene = static_cast<int>(MusicRank::scene);
    const auto first = [&] { return g1 == 1.0f && g2 == 0.0f; };
    const auto second = [&] { return g1 == 0.0f && g2 == 1.0f; };
    pass(1, menus, village);
    MHF_CHECK(second());
    pass(1, village, village); // the same rank: what plays goes on
    MHF_CHECK(second());
    pass(1, film, village);
    MHF_CHECK(first());
    pass(1, film, quest); // the second goes on a quest: at once
    MHF_CHECK(second());
    pass(2, village, kNone); // a quiet moment there
    MHF_CHECK(g1 == 0.0f);
    pass(2, village, kNone); // no music there for longer: the village's
    MHF_CHECK(g1 == 1.0f);
    pass(1, village, quest);
    MHF_CHECK(second());
    pass(1, quest, quest); // two fights: the one that plays goes on
    MHF_CHECK(second());
    pass(1, scene, quest, 5); // the first meets the monster
    MHF_CHECK(first());
    pass(1, quest, scene, 0, 5); // the second sees the same scene later: the fight goes on
    MHF_CHECK(first());
    pass(1, quest, scene, 0, 6); // another one
    MHF_CHECK(second());
    pass(2.5, quest, kNone); // it ends: the fight's music is not kept waiting as long as the village's
    MHF_CHECK(g1 == 1.0f);
    pass(1, quest, village);
    MHF_CHECK(first());
    pass(1, village, village); // back home
    MHF_CHECK(first());

    // The first leaves a scene the second still sees: no silence for the length of a fight's pause.
    t += 40.0;
    pass(1, scene, scene, 7, 7);
    MHF_CHECK(first());
    pass(1.2, kNone, scene, 0, 7);
    MHF_CHECK(g2 == 1.0f);
    // Between two fights it is longer than that, and shorter than for the village.
    t += 40.0;
    pass(1, quest, quest);
    MHF_CHECK(first());
    pass(1.3, kNone, quest);
    MHF_CHECK(g2 == 0.0f);
    pass(0.8, kNone, quest);
    MHF_CHECK(g2 == 1.0f);
    t += 40.0;
    pass(1, quest, village);
    pass(2.8, kNone, village);
    MHF_CHECK(g2 == 0.0f);
    // A scene that nobody heard, as another one was playing, is still new when the other player sees it.
    t += 700.0;
    pass(1, scene, scene, 8, 9);
    MHF_CHECK(first());
    pass(1, scene, quest, 9);
    MHF_CHECK(first());
    pass(4, kNone, quest);
    pass(1, scene, quest, 9);
    MHF_CHECK(first());
}

// Four players: exactly one is heard, the earliest of the highest rank, and a change is a fade, not a step.
void four() {
    const int games[4] = {};
    SharedMusic m;
    double t = 100.0, most = 0;
    float gain[4] = {}, before[4] = {};
    const auto pass = [&](double seconds, std::initializer_list<MusicRank> ranks) {
        for (const double end = t + seconds; t < end; t += 0.05) {
            int i = 0;
            for (const MusicRank rank : ranks) {
                before[i] = gain[i];
                gain[i] = m.background(&games[i], i, rank, t);
                if (t > 100.2) most = std::max(most, static_cast<double>(std::abs(gain[i] - before[i])));
                ++i;
            }
        }
    };
    const auto heard = [&](int who) {
        for (int i = 0; i < 4; ++i) {
            if (gain[i] != (i == who ? 1.0f : 0.0f)) return false;
        }
        return true;
    };
    using enum MusicRank;
    pass(1, {village, village, village, village});
    MHF_CHECK(heard(0));
    pass(1, {village, village, quest, quest});
    MHF_CHECK(heard(2)); // not the last of them
    pass(1, {village, village, village, quest});
    MHF_CHECK(heard(3));
    pass(1, {menus, village, menus, village});
    MHF_CHECK(heard(3));
    MHF_CHECK(most > 0.05 && most < 0.2);
}

} // namespace

int main() {
    rules();
    ranks();
    four();
    mhf::psp::RuntimeOptions first_options, second_options;
    second_options.player = 1;
    mhf::psp::Runtime first(first_options), second(second_options);
    for (mhf::psp::Runtime *rt : {&first, &second}) {
        set_up(*rt);
        rt->set_sas_plays_music(true);
        start(*rt, 0, kVag, kSide, 0x0800); // the menu's music, left and right
        start(*rt, 1, kVag + kSide, kSide, 0x0800);
    }
    MHF_CHECK(loudness(first) > 1000);
    MHF_CHECK(loudness(second) == 0);
    // The second player tries a voice in the character creation: heard, though the music is not.
    start(second, 2, kVag + 2 * kSide, 0x2000, 0x0800);
    loudness(first);
    MHF_CHECK(loudness(second) > 1000);
    // The music volume leaves the sounds alone.
    first.set_volumes(0, 100);
    MHF_CHECK(loudness(first) == 0);
    start(first, 3, kVag + 2 * kSide + 0x4000, 0x2000, 0x0800);
    MHF_CHECK(loudness(first) > 1000);
    // The first player has the music at none: the second's game is heard, as if the first had none.
    std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(SharedMusic::kHold * 1000) + 100));
    loudness(first);
    call(second, 0xA0CF2FA4u, {kCore, 2}); // (its voice from above, off)
    MHF_CHECK(loudness(second) > 1000);
    return mhf::test::finish("shared_music");
}
