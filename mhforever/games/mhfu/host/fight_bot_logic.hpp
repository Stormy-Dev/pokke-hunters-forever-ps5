#pragma once

// A small fighting bot for the test autopilot (main.cpp, MHF_FIGHT): one hunter fights one monster the way a player
// would, with the stick and the buttons only. Pure logic, without the game's memory: fight_bot.cpp reads the hunter, the
// monster and the camera and hands them in as a FightView; the bot answers with the pad to hold this frame.
//
// It walks at the monster (the weapon away on a longer way when set, as a player runs; around what stops the hunter
// when set, Walker), turns to it with the stick (the stick is relative to the view drawn, as for a player; without the
// camera the bot learns where the view is from the hunter's walking), and starts a combo only while the hunter can
// act: the presses of the combo come in a rhythm while the attacks go on, the stick still. Then it waits for the
// hunter's recovery and judges the combo: one that hit nothing brings the hunter closer next time. Thrown, stunned or
// held by the monster, the hunter is let be for a moment (to see it) and then freed, or shaken free as a player does.
// Nothing in it is tied to player 1: another hunter (a companion) could be driven by a second FightBot.

#include <cstdint>
#include <string_view>

namespace mhf::mhfu::fight {

// An angle as the game keeps it: 65536 a turn, 0 facing +z, 16384 facing +x.
using Angle = std::uint16_t;
[[nodiscard]] Angle angle_towards(float from_x, float from_z, float to_x, float to_z);
// b - a, -32768..32767.
[[nodiscard]] int angle_difference(Angle a, Angle b);

// The weapon classes, as the game numbers them (mh_weapon_model_classes; 8 is the hunting horn).
enum class Weapon : std::uint8_t {
    great_sword = 0, heavy_bowgun = 1, hammer = 2, lance = 3, sword_and_shield = 4, light_bowgun = 5,
    dual_swords = 6, long_sword = 7, hunting_horn = 8, gunlance = 9, bow = 10, unknown = 255,
};
[[nodiscard]] std::string_view weapon_name(Weapon weapon);

// How a class is fought: how far in front of the hunter its attacks reach, and the presses of one combo.
struct WeaponStyle {
    float reach = 0.0f;               // world units in front of the hunter
    std::uint32_t combo[4] = {};      // one press after another, 0 ends the combo early
};
[[nodiscard]] WeaponStyle weapon_style(Weapon weapon);

// What the hunter is doing, as far as the bot needs to know (fight_bot.cpp tells it from the hunter's action).
enum class Condition : std::uint8_t {
    free,       // standing or walking: can act (with the weapon out or away)
    attacking,  // in an attack, or another action with the weapon (drawing it, putting it away)
    recovering, // an action of its own that is not over yet (a roll, landing, getting up)
    hit,        // flinching from a hit
    thrown,     // knocked down: flying, lying on the ground
    stunned,    // dizzy (the stars)
    held,       // another of the monster's effects on the hunter (a roar, wind, a tremor, paralysis)
    other,      // anything else (gathering, items, carving)
};
[[nodiscard]] std::string_view condition_name(Condition condition);
// Thrown, stunned or held: the monster keeps the hunter from acting, and the bot frees the hunter after a moment.
[[nodiscard]] constexpr bool disabled(Condition c) {
    return c == Condition::thrown || c == Condition::stunned || c == Condition::held;
}

struct FightView {
    double now = 0.0; // seconds of game time (logic frames / 30), so that the bot acts the same at any frame rate
    // the hunter
    float x = 0.0f, z = 0.0f;
    Angle facing = 0;
    Condition condition = Condition::free;
    std::uint32_t action = 0;    // the action, any number that changes when a new one starts (group, step)
    bool weapon_out = false;
    Weapon weapon = Weapon::unknown;
    // where to aim: the monster's middle, or a part of it (a giant monster's leg)
    float target_x = 0.0f, target_z = 0.0f;
    float target_size = -1.0f; // how far the target's body reaches out from there, < 0 not known (a guess is used)
    // the camera's yaw (the direction from what it looks at to the eye), when known
    bool camera_known = false;
    Angle camera = 0;
};

// The pad for one frame: the left stick (-127..127 each way, up is negative y) and the buttons held.
struct FightPad {
    int stick_x = 0, stick_y = 0;
    std::uint32_t buttons = 0;
    bool end_condition = false; // the hunter has been shown thrown, stunned or held long enough: end it in memory now
};

// The stick that walks the hunter towards world angle `way` with the camera at `camera` (a full push). The stick is
// relative to the camera: up walks away from the eye (camera + 32768), right turns the way down (found 2026-12-13).
void stick_towards(Angle way, Angle camera, int &x, int &y);
// The world angle the stick (x, y) walks towards with the camera at `camera`; the inverse of stick_towards.
[[nodiscard]] Angle stick_way(int x, int y, Angle camera);

// Walking to a place as a player does without a map of the ground: straight at it; when the hunter does not get on
// (a wall, a rock, a ledge) a detour to one side, then to the other, wider each time, and after a few back over ground
// it walked before (the place of it nearest to the goal), from where the straight way may be free.
class Walker {
public:
    // The way to walk now from (x, z) to (goal_x, goal_z). `pushed`: the hunter was walked by the stick since the last
    // call (free, the stick pushed); only then does standing still count as being stuck.
    [[nodiscard]] Angle way(double now, float x, float z, float goal_x, float goal_z, bool pushed);
    // Times the hunter was stuck so far (each starts a detour).
    [[nodiscard]] int stuck_count() const { return stuck_; }
    [[nodiscard]] bool detouring(double now) const { return now < detour_until_ || crumb_; }

private:
    static constexpr int kCrumbsMost = 300;
    float crumbs_x_[kCrumbsMost] = {}, crumbs_z_[kCrumbsMost] = {};
    int crumbs_ = 0, crumb_next_ = 0;
    float last_crumb_x_ = 1e9f, last_crumb_z_ = 1e9f;
    double check_at_ = -1.0;          // when the progress is looked at next (< 0: not walking)
    float check_x_ = 0.0f, check_z_ = 0.0f;
    float goal_x_ = 1e9f, goal_z_ = 1e9f;
    float best_ = 1e9f;               // the nearest to the goal since the last detour began
    int attempts_ = 0, stuck_ = 0;
    double detour_until_ = 0.0;
    int detour_ = 0;                  // the detour's angle off the straight way
    bool crumb_ = false;              // walking back to ground walked before
    float crumb_x_ = 0.0f, crumb_z_ = 0.0f;
    double crumb_until_ = 0.0;
};

struct FightBotSettings {
    double show_condition = 0.5; // seconds a disabling condition is shown before it is ended (< 0: never ended)
    float far = -1.0f;           // past this the weapon goes away for running (< 0: never, it stays out while fighting)
    bool walk_around = false;    // walk around what stops the hunter (Walker); without, straight at the monster
};

class FightBot {
public:
    enum class State : std::uint8_t { approach, align, combo, recover, disabled, evade };

    explicit FightBot(FightBotSettings settings = {}) : settings_(settings) {}

    FightPad update(const FightView &view);
    // Walking to (goal_x, goal_z) instead (another zone's exit, a body to carve), the weapon away on a long way when
    // set (FightBotSettings::far), around what stops the hunter when set; the fight starts afresh at the next update.
    FightPad travel(const FightView &view, float goal_x, float goal_z);
    // The last combo landed (the monster lost health from its first press to the hunter's recovery) or not. Called by
    // fight_bot.cpp as the bot leaves State::recover.
    void combo_result(bool landed);

    [[nodiscard]] State state() const { return state_; }
    [[nodiscard]] static std::string_view state_name(State state);
    // A combo just ended (the recover state is over): fight_bot.cpp judges it and calls combo_result.
    [[nodiscard]] bool combo_over() const { return combo_over_; }
    [[nodiscard]] int combos() const { return combos_; }
    [[nodiscard]] int conditions_ended() const { return conditions_ended_; }
    // The distance from the monster's middle the bot swings from: the weapon's reach plus a guess at the monster's
    // size at first, closer after each combo that hit nothing, a little farther after each that hit.
    [[nodiscard]] float swing_distance() const { return swing_distance_; }

    // How far the view the stick goes by is off the camera's yaw, as learnt from the hunter's walking.
    [[nodiscard]] int stuck_count() const { return walker_.stuck_count(); }
    [[nodiscard]] int orientation_off() const { return static_cast<std::int16_t>(orientation_off_); }

private:
    FightPad decide(const FightView &view);
    void after(const FightView &view, const FightPad &pad);
    void note_condition(const FightView &view);
    [[nodiscard]] Angle walk_way(const FightView &view, float goal_x, float goal_z);
    [[nodiscard]] bool shake(const FightView &view, FightPad &pad);
    void learn_orientation(const FightView &view);
    [[nodiscard]] Angle camera_yaw(const FightView &view) const;
    void enter(State state, double now);
    void stick_to(const FightView &view, Angle way, FightPad &pad) const;

    FightBotSettings settings_;
    State state_ = State::approach;
    double since_ = 0.0;            // when the state was entered
    int attacks_ = 0;                  // attacks of this combo begun so far
    std::uint32_t attack_action_ = 0;  // the action of the last one
    double tap_at_ = 0.0, tap_until_ = 0.0; // the next tap of a button, and the end of the one held
    bool combo_over_ = false;
    int combos_ = 0, conditions_ended_ = 0;
    Condition last_condition_ = Condition::free;
    double condition_since_ = 0.0;
    bool condition_ended_ = false;
    float swing_distance_ = -1.0f; // < 0: the weapon's start value is set on the first update
    float swing_most_ = 0.0f, swing_least_ = 0.0f;
    float swing_for_size_ = -2.0f; // the target size the swing distance was set for
    Weapon weapon_ = Weapon::unknown;
    // the stick of the last frame and since when it is held so, where the hunter was then; the view's yaw learnt
    int stick_x_ = 0, stick_y_ = 0;
    double stick_since_ = 0.0;
    float walked_x_ = 0.0f, walked_z_ = 0.0f;
    Angle orientation_off_ = 0;
    Walker walker_;
    int orientation_samples_ = 0;
};

} // namespace mhf::mhfu::fight
