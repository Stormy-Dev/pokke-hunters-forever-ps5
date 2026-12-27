// The test autopilot's fighting bot (games/mhfu/host/fight_bot_logic.hpp): angles, the camera-relative stick, and the
// bot's states against a made-up hunter and monster. No game data.

#include "check.hpp"
#include "fight_bot_logic.hpp"

#include <cmath>
#include <cstdlib>

using namespace mhf::mhfu::fight;

namespace {

constexpr std::uint32_t kTriangle = 0x001000u, kSquare = 0x008000u;
constexpr double kFrame = 1.0 / 30.0;

bool near_angle(Angle a, Angle b, int within) { return std::abs(angle_difference(a, b)) <= within; }

// A hunter at the origin facing +z, the monster `distance` ahead (+z), the camera behind the hunter.
FightView view_at(double now, float distance) {
    FightView v;
    v.now = now;
    v.facing = 0;
    v.weapon = Weapon::long_sword;
    v.weapon_out = true;
    v.target_z = distance;
    v.camera_known = true;
    v.camera = 0x8000;
    return v;
}

} // namespace

int main() {
    // Angles: 0 faces +z, a quarter turn +x.
    MHF_CHECK(angle_towards(0, 0, 0, 10) == 0);
    MHF_CHECK(angle_towards(0, 0, 10, 0) == 0x4000);
    MHF_CHECK(angle_towards(0, 0, 0, -10) == 0x8000);
    MHF_CHECK(angle_difference(0xFF00, 0x0100) == 0x200);
    MHF_CHECK(angle_difference(0x0100, 0xFF00) == -0x200);

    // The stick: up walks away from the eye, at any camera; right turns the way down; the inverse gives it back.
    for (const Angle camera : {Angle{0}, Angle{0x4000}, Angle{0x8000}, Angle{0x1234}}) {
        int x = 0, y = 0;
        stick_towards(static_cast<Angle>(camera + 0x8000), camera, x, y);
        MHF_CHECK(std::abs(x) <= 1 && y == -127);
        stick_towards(static_cast<Angle>(camera + 0x8000 - 0x4000), camera, x, y);
        MHF_CHECK(x == 127 && std::abs(y) <= 1);
        for (int way = 0; way < 0x10000; way += 0x1111) {
            stick_towards(static_cast<Angle>(way), camera, x, y);
            MHF_CHECK(near_angle(stick_way(x, y, camera), static_cast<Angle>(way), 300));
        }
    }

    // Far away with the weapon out, with a distance for running set (as a player on a longer way): put it away first
    // (Square), then run at the monster (stick up, camera behind). Without one (the default) it stays out.
    {
        FightBotSettings settings;
        settings.far = 800.0f;
        FightBot bot(settings);
        FightPad pad = bot.update(view_at(0.0, 3000.0));
        MHF_CHECK(bot.state() == FightBot::State::approach && pad.buttons == kSquare);
        FightView v = view_at(0.5, 3000.0);
        v.weapon_out = false;
        pad = bot.update(v);
        MHF_CHECK(pad.buttons == 0 && std::abs(pad.stick_x) <= 1 && pad.stick_y == -127);
        FightBot keeps;
        pad = keeps.update(view_at(0.0, 3000.0));
        MHF_CHECK(pad.buttons == 0 && pad.stick_y == -127);
    }

    // Close and facing it: the combo's first press with the stick towards the monster; the next press only once that
    // attack is under way, then again in a rhythm until the next attack begins.
    {
        FightBot bot;
        double t = 0.0;
        FightPad pad = bot.update(view_at(t, 200.0));
        // facing it with the weapon out: the stick stays still (pushed, the press would be a lunge)
        MHF_CHECK(bot.state() == FightBot::State::combo && pad.buttons == kTriangle && pad.stick_x == 0 && pad.stick_y == 0);
        pad = bot.update(view_at(t += kFrame, 200.0));
        MHF_CHECK(pad.buttons == kTriangle); // still held
        for (int i = 0; i < 4; ++i) pad = bot.update(view_at(t += kFrame, 200.0));
        MHF_CHECK(pad.buttons == 0); // let go
        FightView v = view_at(t += kFrame, 200.0);
        v.condition = Condition::attacking;
        v.action = 0x104;
        constexpr std::uint32_t kCircle = 0x002000u; // the long sword's second press
        int taps = 0;
        bool down = false;
        for (int i = 0; i < 30; ++i) { // one second of the first attack
            v.now = t += kFrame;
            pad = bot.update(v);
            if (i < 6) MHF_CHECK(pad.buttons == 0); // not while it has just begun
            if (pad.buttons == kCircle && !down) ++taps;
            down = pad.buttons == kCircle;
        }
        MHF_CHECK(taps >= 2 && taps <= 4 && bot.combos() == 1);
        // The second attack begins, then the hunter recovers: the combo is over and judged.
        v.action = 0x114;
        v.now = t += kFrame;
        pad = bot.update(v);
        MHF_CHECK(bot.state() == FightBot::State::combo);
        v.now = t += kFrame;
        v.condition = Condition::recovering;
        pad = bot.update(v);
        MHF_CHECK(bot.state() == FightBot::State::recover && pad.buttons == 0);
        pad = bot.update(view_at(t += kFrame, 200.0));
        MHF_CHECK(bot.combo_over() && bot.state() == FightBot::State::approach);
        // A miss brings the hunter closer, but never closer than part of the weapon's reach.
        const float before = bot.swing_distance();
        bot.combo_result(false);
        MHF_CHECK(bot.swing_distance() < before);
        for (int i = 0; i < 50; ++i) bot.combo_result(false);
        MHF_CHECK(bot.swing_distance() >= weapon_style(Weapon::long_sword).reach * 0.6f - 0.01f);
    }
    // With the weapon away the first press is the drawing swing, the stick towards the monster.
    {
        FightBot bot;
        FightView v = view_at(0.0, 200.0);
        v.weapon_out = false;
        const FightPad pad = bot.update(v);
        MHF_CHECK(pad.buttons == kTriangle && pad.stick_y == -127);
    }
    // A combo whose presses bring no attack is given up.
    {
        FightBot bot;
        double t = 0.0;
        bool over = false;
        for (int i = 0; i < 30; ++i) {
            bot.update(view_at(t += kFrame, 200.0));
            over = over || bot.combo_over();
        }
        MHF_CHECK(over && bot.combos() == 2); // given up after kPressLost, then a new one
    }
    // A giant's leg as the target: the hunter swings from close to it, not from the guess for a monster's middle.
    {
        FightBot bot;
        FightView v = view_at(0.0, 200.0);
        bot.update(v);
        const float middle = bot.swing_distance();
        v.target_size = 60.0f;
        v.now = 0.1;
        bot.update(v);
        MHF_CHECK(bot.swing_distance() < middle);
    }

    // Facing away: turn with the stick first (no press), then swing.
    {
        FightBot bot;
        FightView v = view_at(0.0, 200.0);
        v.facing = 0x8000;
        FightPad pad = bot.update(v);
        MHF_CHECK(bot.state() == FightBot::State::align && pad.buttons == 0 && pad.stick_y == -127);
        v.facing = 0;
        v.now = 0.1;
        pad = bot.update(v);
        MHF_CHECK(bot.state() == FightBot::State::combo && pad.buttons == kTriangle);
    }

    // Thrown: shown for half a second without a press, then ended once; never ended with a negative time.
    for (const Condition c : {Condition::thrown, Condition::stunned, Condition::held}) {
        FightBot bot;
        FightView v = view_at(0.0, 200.0);
        v.condition = c;
        FightPad pad = bot.update(v);
        MHF_CHECK(bot.state() == FightBot::State::disabled && !pad.end_condition && pad.buttons == 0);
        v.now = 0.4;
        pad = bot.update(v);
        MHF_CHECK(!pad.end_condition && pad.buttons == 0 && pad.stick_x == 0);
        v.now = 0.5;
        pad = bot.update(v);
        MHF_CHECK(pad.end_condition && bot.conditions_ended() == 1);
        v.now = 0.6;
        pad = bot.update(v);
        MHF_CHECK(!pad.end_condition && pad.stick_x != 0); // not ended in memory after all: shaken off instead
    }
    {
        FightBot bot(FightBotSettings{-1.0});
        FightView v = view_at(0.0, 200.0);
        v.condition = Condition::stunned;
        for (int i = 0; i < 90; ++i) {
            v.now = i * kFrame;
            MHF_CHECK(!bot.update(v).end_condition);
        }
        MHF_CHECK(bot.update(v).stick_x != 0);
    }

    // The camera not known (its yaw a quarter turn from where the bot first guesses): the bot learns it from the
    // hunter's walking and then walks straight at the monster.
    {
        FightBot bot;
        FightView v = view_at(0.0, 3000.0);
        v.target_x = 2000.0f, v.target_z = 2000.0f;
        v.camera_known = false;
        const Angle drawn = 0x4000;
        int off = 0;
        for (int i = 0; i < 150; ++i) {
            v.now = i * kFrame;
            const FightPad pad = bot.update(v);
            if (pad.stick_x == 0 && pad.stick_y == 0) continue;
            const Angle walked = stick_way(pad.stick_x, pad.stick_y, drawn); // where the game walks the hunter
            const double a = static_cast<double>(walked) / 65536.0 * 6.283185307179586;
            v.x += static_cast<float>(std::sin(a) * 10.0);
            v.z += static_cast<float>(std::cos(a) * 10.0);
            v.facing = walked;
            off = angle_difference(walked, angle_towards(v.x, v.z, v.target_x, v.target_z));
        }
        MHF_CHECK(std::abs(off) < 1500);
        MHF_CHECK(std::abs(angle_difference(static_cast<Angle>(bot.orientation_off()), 0x4000)) < 1500);
    }

    // Walking around: pushed but not moving, the walker turns aside, one side then the other.
    {
        Walker w;
        double t = 0.0;
        Angle way = 0;
        for (; t < 0.9; t += kFrame) way = w.way(t, 0.0f, 0.0f, 0.0f, 1000.0f, true);
        MHF_CHECK(way == 0 && w.stuck_count() == 0);
        for (; t < 1.1; t += kFrame) way = w.way(t, 0.0f, 0.0f, 0.0f, 1000.0f, true);
        const int first = angle_difference(0, way);
        MHF_CHECK(w.stuck_count() == 1 && std::abs(first) > 8000);
        for (; t < 2.2; t += kFrame) way = w.way(t, 0.0f, 0.0f, 0.0f, 1000.0f, true);
        const int second = angle_difference(0, way);
        MHF_CHECK(w.stuck_count() == 2 && (first > 0) != (second > 0));
        // not pushed (an attack, a condition): standing still is no sign of being stuck
        Walker idle;
        for (double u = 0.0; u < 3.0; u += kFrame) way = idle.way(u, 0.0f, 0.0f, 0.0f, 1000.0f, false);
        MHF_CHECK(idle.stuck_count() == 0 && way == 0);
    }

    return mhf::test::finish("mhfu_fight_bot");
}
