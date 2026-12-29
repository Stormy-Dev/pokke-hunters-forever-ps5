// The test autopilot's look around (games/mhfu/host/look_bot_logic.hpp): the stick's curve, its pauses, the same swings at
// every frame rate, and letting go at once when the camera does not take the stick. No game data.

#include "check.hpp"
#include "look_bot_logic.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

using namespace mhf::mhfu::look;

int main() {
    // Many swings of four players: within what a hand does, and never a jump of the stick from frame to frame.
    int up = 0, down = 0, left = 0, right = 0, slow = 0, round = 0, back = 0;
    float steepest = 0.0f;
    for (int player = 1; player <= 4; ++player) {
        for (std::uint32_t n = 0; n < 500; ++n) {
            const Swing s = swing(1, player, 1, n);
            MHF_CHECK(s.pause >= 1.0 && s.pause <= 5.0);
            MHF_CHECK(s.length >= 0.3 && s.length <= 2.5);
            MHF_CHECK(s.ease_in > 0.0 && s.ease_out > 0.0 && s.ease_in + s.ease_out <= s.length + 1e-9);
            MHF_CHECK(std::abs(s.x) >= 0.35f && std::abs(s.x) <= 1.0f && std::abs(s.y) <= 0.45f);
            (s.x < 0.0f ? left : right)++;
            if (s.y != 0.0f) (s.y < 0.0f ? up : down)++;
            if (std::abs(s.x) < 0.6f && s.length > 1.0) ++slow;
            if (std::abs(s.x) >= 0.9f) ++round;
            if (s.back_length > 0.0) ++back;
            MHF_CHECK(s.back_x * s.x <= 0.0f);
            Push last;
            float most = 0.0f;
            for (double t = 0.0; t < s.whole() + 0.1; t += 1.0 / 30.0) {
                const Push p = push_at(s, t);
                steepest = std::max({steepest, std::abs(p.x - last.x), std::abs(p.y - last.y)});
                most = std::max(most, std::abs(p.x));
                last = p;
            }
            MHF_CHECK(last.x == 0.0f && last.y == 0.0f); // let go at the end
            MHF_CHECK(most <= std::abs(s.x) && most > 0.5f * std::abs(s.x));
        }
    }
    MHF_CHECK(steepest < 0.3f); // of a full push, in a frame of the game
    MHF_CHECK(left > 800 && right > 800 && up > 200 && down > 200 && slow > 300 && round > 300 && back > 900);

    // The same seed: the same swings; another player, seed or part of the game: others.
    MHF_CHECK(swing(1, 1, 1, 3).x == swing(1, 1, 1, 3).x && swing(1, 1, 1, 3).pause == swing(1, 1, 1, 3).pause);
    MHF_CHECK(swing(1, 1, 1, 3).pause != swing(1, 2, 1, 3).pause);
    MHF_CHECK(swing(1, 1, 1, 3).pause != swing(2, 1, 1, 3).pause);
    MHF_CHECK(swing(1, 1, 1, 3).pause != swing(1, 1, 0, 3).pause);

    // One player over two minutes, at 30 and at 120 game frames a second: as many swings, begun at the same moments.
    const auto begun = [](int rate) {
        LookBot bot(7, 2);
        std::vector<double> at;
        int ends = 0;
        for (int i = 0; i < 120 * rate; ++i) {
            const Push p = bot.frame(1.0 / rate, true, 1);
            if (bot.began()) at.push_back(static_cast<double>(i) / rate);
            if (bot.ended()) ++ends;
            MHF_CHECK(!bot.cut());
            if (!bot.swinging()) MHF_CHECK(p.x == 0.0f && p.y == 0.0f);
        }
        MHF_CHECK(ends + 1 >= static_cast<int>(at.size()));
        return at;
    };
    const std::vector<double> slowly = begun(30), quickly = begun(120);
    MHF_CHECK(slowly.size() > 15 && slowly.size() < 60);
    MHF_CHECK(slowly.size() == quickly.size());
    // Each end falls on a frame, so the slower one may fall behind by one frame a swing.
    for (std::size_t i = 0; i < std::min(slowly.size(), quickly.size()); ++i)
        MHF_CHECK(std::abs(slowly[i] - quickly[i]) < static_cast<double>(i + 1) * 2.0 / 30.0);

    // A menu takes the pad: the stick is let go in that frame, the time stands still, and the next swing starts with its pause.
    LookBot bot(1, 1);
    while (!bot.swinging()) (void)bot.frame(1.0 / 30.0, true, 1);
    for (int i = 0; i < 3; ++i) (void)bot.frame(1.0 / 30.0, true, 1);
    const Push let_go = bot.frame(1.0 / 30.0, false, 1);
    MHF_CHECK(let_go.x == 0.0f && let_go.y == 0.0f && bot.ended() && bot.cut() && bot.number() == 1);
    for (int i = 0; i < 1000; ++i) (void)bot.frame(1.0 / 30.0, false, 1);
    MHF_CHECK(!bot.swinging() && bot.number() == 1);
    int waited = 0;
    while (!bot.swinging()) (void)bot.frame(1.0 / 30.0, true, 1), ++waited;
    MHF_CHECK(waited >= 29);
    // Another part of the game: from its first swing.
    (void)bot.frame(1.0 / 30.0, true, 0);
    MHF_CHECK(bot.ended() && bot.cut() && bot.number() == 0 && bot.now().pause == swing(1, 1, 0, 0).pause);
    return mhf::test::finish("mhfu_look_bot");
}
