#include "fight_bot_logic.hpp"

#include <algorithm>
#include <cmath>

namespace mhf::mhfu::fight {
namespace {

constexpr double kTau = 6.283185307179586;
constexpr std::uint32_t kTriangle = 0x001000u, kCircle = 0x002000u, kCross = 0x004000u, kSquare = 0x008000u;
constexpr int kStickMost = 127;
constexpr double kPressTime = 0.1;        // a press holds its button this long (3 logic frames)
constexpr int kFacedWithin = 2200;        // the hunter faces the monster closely enough to swing (about 12 degrees)
constexpr float kChainReach = 1.4f;       // a chain goes on while the monster is this near (times the swing distance)
constexpr int kChainFacing = 8000;        // and the hunter faces it this closely (45 degrees)
constexpr int kTurnInCombo = 5500;
constexpr double kLearnAfter = 0.2;       // the stick held still this long before the walk tells the view's yaw
constexpr float kLearnMoved = 2.0f, kLearnMovedMost = 60.0f; // a frame's walk (less: standing; more: thrown, put)
constexpr int kLearnShare = 6;
// Walker: stuck when pushed for kStuckAfter seconds but moved less than kStuckMoved; detours kDetourFor seconds at
// kDetourFirst off the straight way, kDetourWider more every second one, at most kDetourMost; after kCrumbAfter
// detours without getting kGotOn nearer, back to ground walked before (a crumb every kCrumbEvery).
constexpr double kStuckAfter = 1.0, kDetourFor = 1.2, kCrumbFor = 4.0;
constexpr float kStuckMoved = 40.0f, kGotOn = 300.0f, kNewGoal = 400.0f;
constexpr int kDetourFirst = 11000, kDetourWider = 4500, kDetourMost = 22000; // 60, 25 more, 120 degrees
constexpr int kCrumbAfter = 4;
constexpr float kCrumbEvery = 100.0f, kCrumbAway = 250.0f, kCrumbReached = 60.0f;
constexpr int kStillWithin = 1200;        // a stick within this of the last frame's is held still (about 7 degrees)            // each sample moves the yaw learnt this part of the way        // facing farther off than this (30 degrees) a combo's press turns the hunter
constexpr double kAlignMost = 0.6;        // turning longer than this, the first press (with the stick) turns the rest
constexpr double kFirstTap = 0.25;        // the next press of a combo from this long into the attack before it
constexpr double kTapEvery = 0.25;        // and again this often until the next attack begins
constexpr double kPressLost = 0.7;        // no attack this long after a press: the press was lost
constexpr double kRecoverMost = 3.0;      // the hunter not free this long after a combo: go on anyway
constexpr float kMonsterGuess = 250.0f;   // the monster's half size guessed at first (a Kirin's 150, a Teostra's 400)
constexpr double kSheathEvery = 1.5;

double seconds_in(double now, double since) { return now - since; }

} // namespace

Angle angle_towards(float from_x, float from_z, float to_x, float to_z) {
    const double a = std::atan2(static_cast<double>(to_x - from_x), static_cast<double>(to_z - from_z));
    return static_cast<Angle>(static_cast<std::int32_t>(std::lround(a / kTau * 65536.0)) & 0xFFFF);
}

int angle_difference(Angle a, Angle b) { return static_cast<std::int16_t>(static_cast<std::uint16_t>(b - a)); }

std::string_view weapon_name(Weapon weapon) {
    switch (weapon) {
    case Weapon::great_sword: return "great sword";
    case Weapon::heavy_bowgun: return "heavy bowgun";
    case Weapon::hammer: return "hammer";
    case Weapon::lance: return "lance";
    case Weapon::sword_and_shield: return "sword and shield";
    case Weapon::light_bowgun: return "light bowgun";
    case Weapon::dual_swords: return "dual swords";
    case Weapon::long_sword: return "long sword";
    case Weapon::hunting_horn: return "hunting horn";
    case Weapon::gunlance: return "gunlance";
    case Weapon::bow: return "bow";
    case Weapon::unknown: break;
    }
    return "unknown";
}

// Triangle chains are the plain combos of the blademaster classes (each press the next swing of the chain); only the
// long sword's (Triangle, Circle, Triangle: steps 4, 20, 24) was seen, the others are a player's guess. The gunners'
// classes are not fought yet (Triangle reloads): they get the same and only walk and swing.
WeaponStyle weapon_style(Weapon weapon) {
    switch (weapon) {
    case Weapon::great_sword: return {170.0f, {kTriangle, kTriangle, 0, 0}};
    case Weapon::long_sword: return {170.0f, {kTriangle, kCircle, kTriangle, kCircle}}; // steps 4, 20, 24 (seen)
    case Weapon::hammer: return {120.0f, {kTriangle, kTriangle, kTriangle, 0}};
    case Weapon::hunting_horn: return {130.0f, {kTriangle, kTriangle, kTriangle, 0}};
    case Weapon::lance: return {180.0f, {kTriangle, kTriangle, kTriangle, 0}};
    case Weapon::gunlance: return {170.0f, {kTriangle, kTriangle, kTriangle, 0}};
    case Weapon::sword_and_shield: return {100.0f, {kTriangle, kTriangle, kTriangle, kTriangle}};
    case Weapon::dual_swords: return {100.0f, {kTriangle, kTriangle, kTriangle, 0}};
    default: return {120.0f, {kTriangle, kTriangle, 0, 0}};
    }
}

std::string_view condition_name(Condition condition) {
    switch (condition) {
    case Condition::free: return "free";
    case Condition::attacking: return "attacking";
    case Condition::recovering: return "recovering";
    case Condition::hit: return "hit";
    case Condition::thrown: return "thrown";
    case Condition::stunned: return "stunned";
    case Condition::held: return "held";
    case Condition::other: return "other";
    }
    return "?";
}

void stick_towards(Angle way, Angle camera, int &x, int &y) {
    // the stick's own angle (0 up, a quarter turn right): up walks away from the eye, right turns the way down
    const Angle stick = static_cast<Angle>(camera + 0x8000 - way);
    const double a = static_cast<double>(stick) / 65536.0 * kTau;
    x = static_cast<int>(std::lround(std::sin(a) * kStickMost));
    y = static_cast<int>(std::lround(-std::cos(a) * kStickMost));
}

Angle stick_way(int x, int y, Angle camera) {
    const double a = std::atan2(static_cast<double>(x), static_cast<double>(-y));
    const Angle stick = static_cast<Angle>(static_cast<std::int32_t>(std::lround(a / kTau * 65536.0)) & 0xFFFF);
    return static_cast<Angle>(camera + 0x8000 - stick);
}

Angle Walker::way(double now, float x, float z, float goal_x, float goal_z, bool pushed) {
    // Ground walked: a crumb every so far.
    if (std::hypot(x - last_crumb_x_, z - last_crumb_z_) >= kCrumbEvery) {
        crumbs_x_[crumb_next_] = x, crumbs_z_[crumb_next_] = z;
        crumb_next_ = (crumb_next_ + 1) % kCrumbsMost;
        crumbs_ = std::min(crumbs_ + 1, kCrumbsMost);
        last_crumb_x_ = x, last_crumb_z_ = z;
    }
    // Another goal (a monster moves a little all the time: only a big change counts): start afresh.
    if (std::hypot(goal_x - goal_x_, goal_z - goal_z_) > kNewGoal) {
        goal_x_ = goal_x, goal_z_ = goal_z;
        attempts_ = 0, detour_until_ = 0.0, crumb_ = false;
        best_ = 1e9f;
    }
    const float dist = std::hypot(goal_x - x, goal_z - z);
    if (dist < best_ - kGotOn) best_ = dist, attempts_ = 0; // getting on: the detours worked
    best_ = std::min(best_, dist);
    // Stuck: pushed by the stick, but hardly moved in a while.
    if (!pushed) {
        check_at_ = -1.0;
    } else if (check_at_ < 0.0) {
        check_at_ = now + kStuckAfter, check_x_ = x, check_z_ = z;
    } else if (now >= check_at_) {
        if (std::hypot(x - check_x_, z - check_z_) < kStuckMoved) {
            ++stuck_;
            ++attempts_;
            if (attempts_ >= kCrumbAfter && crumbs_ > 0) {
                // Back over ground walked before: the crumb nearest to the goal that is a way off from here.
                float best = 1e9f;
                for (int i = 0; i < crumbs_; ++i) {
                    const float away = std::hypot(crumbs_x_[i] - x, crumbs_z_[i] - z);
                    if (away < kCrumbAway) continue;
                    const float d = std::hypot(goal_x - crumbs_x_[i], goal_z - crumbs_z_[i]) + 0.5f * away;
                    if (d < best) best = d, crumb_x_ = crumbs_x_[i], crumb_z_ = crumbs_z_[i];
                }
                crumb_ = best < 1e9f;
                crumb_until_ = now + kCrumbFor;
                if (crumb_) attempts_ = 0;
            }
            if (!crumb_) {
                // to one side, then the other, wider each time
                const int side = attempts_ % 2 == 1 ? 1 : -1;
                const int wide = std::min(kDetourFirst + kDetourWider * ((attempts_ - 1) / 2), kDetourMost);
                detour_ = side * wide;
                detour_until_ = now + kDetourFor;
            }
        }
        check_at_ = now + kStuckAfter, check_x_ = x, check_z_ = z;
    }
    if (crumb_) {
        if (now < crumb_until_ && std::hypot(crumb_x_ - x, crumb_z_ - z) > kCrumbReached)
            return angle_towards(x, z, crumb_x_, crumb_z_);
        crumb_ = false;
    }
    const Angle straight = angle_towards(x, z, goal_x, goal_z);
    if (now < detour_until_) return static_cast<Angle>(straight + detour_);
    return straight;
}

std::string_view FightBot::state_name(State state) {
    switch (state) {
    case State::approach: return "approach";
    case State::align: return "align";
    case State::combo: return "combo";
    case State::recover: return "recover";
    case State::disabled: return "disabled";
    case State::evade: return "evade";
    }
    return "?";
}

void FightBot::enter(State state, double now) {
    state_ = state;
    since_ = now;
    if (state == State::combo) attacks_ = 0, attack_action_ = 0xFFFFFFFFu, tap_at_ = now, tap_until_ = 0.0;
}

void FightBot::stick_to(const FightView &view, Angle way, FightPad &pad) const {
    if (view.camera_known || orientation_samples_ > 0) {
        stick_towards(way, camera_yaw(view), pad.stick_x, pad.stick_y);
        return;
    }
    // Without the camera and before any walk told where the view is: straight up, to see where the hunter goes.
    pad.stick_x = 0;
    pad.stick_y = -kStickMost;
}

void FightBot::combo_result(bool landed) {
    // Closer after a miss (the monster's body is smaller than guessed, or the swing went past it), a little farther
    // after a hit (a big monster is hit from farther, out of its reach).
    swing_distance_ = landed ? std::min(swing_distance_ * 1.04f, swing_most_)
                             : std::max(swing_distance_ * 0.85f, swing_least_);
}

void FightBot::note_condition(const FightView &view) {
    if (view.condition != last_condition_) {
        if (disabled(view.condition)) condition_since_ = view.now, condition_ended_ = false; // each new one is shown
        last_condition_ = view.condition;
    }
}

FightPad FightBot::update(const FightView &view) {
    note_condition(view);
    learn_orientation(view);
    const FightPad pad = decide(view);
    after(view, pad);
    return pad;
}

FightPad FightBot::travel(const FightView &view, float goal_x, float goal_z) {
    note_condition(view);
    learn_orientation(view);
    if (state_ != State::approach) enter(State::approach, view.now);
    FightPad pad;
    if (!shake(view, pad) && view.condition == Condition::free) {
        const float dist = std::hypot(goal_x - view.x, goal_z - view.z);
        if (view.weapon_out && settings_.far >= 0.0f && dist > settings_.far &&
            std::fmod(view.now, kSheathEvery) < kPressTime)
            pad.buttons = kSquare;
        else
            stick_to(view, walk_way(view, goal_x, goal_z), pad);
    }
    after(view, pad);
    return pad;
}

Angle FightBot::walk_way(const FightView &view, float goal_x, float goal_z) {
    if (!settings_.walk_around) return angle_towards(view.x, view.z, goal_x, goal_z);
    const bool pushed = view.condition == Condition::free && (stick_x_ != 0 || stick_y_ != 0);
    return walker_.way(view.now, view.x, view.z, goal_x, goal_z, pushed);
}

// Thrown, dizzy or held, with the condition not ended (FightBotSettings::show_condition < 0, or not yet): the stick
// from side to side and buttons, as a player shakes it off. True when it is so.
bool FightBot::shake(const FightView &view, FightPad &pad) {
    if (!disabled(view.condition)) return false;
    if (view.now - condition_since_ >= settings_.show_condition) {
        const bool left = static_cast<long>(view.now * 30.0) % 4 < 2;
        pad.stick_x = left ? -kStickMost : kStickMost;
        pad.buttons = left ? kCross : kCircle;
    }
    return true;
}

void FightBot::after(const FightView &view, const FightPad &pad) {
    // held still: the same way within a little (the way to the monster changes a little every frame as it walks)
    const bool same = (pad.stick_x != 0 || pad.stick_y != 0) && (stick_x_ != 0 || stick_y_ != 0) &&
                      std::abs(angle_difference(stick_way(pad.stick_x, pad.stick_y, 0), stick_way(stick_x_, stick_y_, 0))) < kStillWithin;
    if (!same) stick_since_ = view.now;
    stick_x_ = pad.stick_x, stick_y_ = pad.stick_y;
    walked_x_ = view.x, walked_z_ = view.z;
}

// Where the stick walks the hunter, learnt from the hunter's walking, when the camera is not known (with it known,
// the view drawn, the stick goes by it exactly): while the hunter walks freely with the stick held still, the way it
// moves and the stick give the view's yaw, as a player finds it out.
void FightBot::learn_orientation(const FightView &view) {
    if (view.camera_known) return;
    const bool pushed = stick_x_ * stick_x_ + stick_y_ * stick_y_ >= kStickMost * kStickMost * 3 / 4;
    const float moved = std::hypot(view.x - walked_x_, view.z - walked_z_);
    if (view.condition != Condition::free || !pushed || view.now - stick_since_ < kLearnAfter || moved < kLearnMoved ||
        moved > kLearnMovedMost)
        return;
    const Angle way = angle_towards(walked_x_, walked_z_, view.x, view.z);
    const Angle seen = static_cast<Angle>(way - stick_way(stick_x_, stick_y_, 0)); // the view's camera yaw
    const Angle base = view.camera_known ? view.camera : Angle{0};
    const Angle now_guess = static_cast<Angle>(base + orientation_off_);
    // the first sample at once (nothing known yet), then a part of the way each (a step aside or a slope is noise)
    const int share = orientation_samples_ == 0 ? 1 : kLearnShare;
    orientation_off_ = static_cast<Angle>(orientation_off_ + angle_difference(now_guess, seen) / share);
    ++orientation_samples_;
}

Angle FightBot::camera_yaw(const FightView &view) const {
    return static_cast<Angle>((view.camera_known ? view.camera : Angle{0}) + orientation_off_);
}

FightPad FightBot::decide(const FightView &view) {
    FightPad pad;
    const double now = view.now;
    combo_over_ = false;
    const WeaponStyle style = weapon_style(view.weapon);
    if (swing_distance_ < 0.0f || view.weapon != weapon_ || view.target_size != swing_for_size_) {
        // a new weapon, or another kind of target (a giant monster's leg instead of its middle): start afresh
        weapon_ = view.weapon;
        swing_for_size_ = view.target_size;
        const float size = view.target_size >= 0.0f ? view.target_size : kMonsterGuess;
        swing_distance_ = style.reach + size;
        swing_most_ = style.reach + 2.0f * size;
        swing_least_ = style.reach * 0.6f;
    }
    const float dx = view.target_x - view.x, dz = view.target_z - view.z;
    const float dist = std::sqrt(dx * dx + dz * dz);
    const Angle way = angle_towards(view.x, view.z, view.target_x, view.target_z);
    const int err = angle_difference(view.facing, way);

    // The monster's effects on the hunter: shown for a moment, then ended (fight_bot.cpp puts the hunter back on
    // its feet); a condition not ended is shaken off as a player would, the stick from side to side and buttons.
    if (disabled(view.condition)) {
        if (state_ != State::disabled) enter(State::disabled, now);
        if (settings_.show_condition >= 0.0 && !condition_ended_ && now - condition_since_ >= settings_.show_condition) {
            condition_ended_ = true;
            ++conditions_ended_;
            pad.end_condition = true;
            return pad;
        }
        (void)shake(view, pad);
        return pad;
    }
    if (view.condition == Condition::hit || view.condition == Condition::other) {
        if (state_ == State::combo) enter(State::recover, now); // the combo is broken: judge it once free
        return pad;
    }
    if (state_ == State::disabled) {
        // Back on the feet close to the monster after being thrown: roll aside first, out of its next attack.
        if (dist < swing_distance_ * 0.8f && view.condition == Condition::free) enter(State::evade, now);
        else enter(State::approach, now);
    }

    switch (state_) {
    case State::evade:
        if (view.condition == Condition::free && seconds_in(now, since_) < kPressTime) {
            stick_to(view, static_cast<Angle>(way + 0x4000), pad); // across the monster's front
            pad.buttons = kCross;
        } else if (view.condition == Condition::free && seconds_in(now, since_) > 0.3) {
            enter(State::approach, now);
        }
        break;
    case State::approach:
        if (view.condition != Condition::free) break;
        if (dist <= swing_distance_) {
            enter(State::align, now);
            [[fallthrough]];
        } else {
            // Far (when set): the weapon away, to run (a drawn weapon walks), as a player does on a longer way; the
            // first press later draws it with a swing.
            if (view.weapon_out && settings_.far >= 0.0f && dist > settings_.far &&
                std::fmod(seconds_in(now, since_), kSheathEvery) < kPressTime) {
                pad.buttons = kSquare;
            } else {
                stick_to(view, walk_way(view, view.target_x, view.target_z), pad);
            }
            break;
        }
    case State::align:
        if (view.condition != Condition::free) break;
        if (dist > swing_distance_ * 1.3f) {
            enter(State::approach, now);
            stick_to(view, way, pad);
            break;
        }
        if (std::abs(err) > kFacedWithin && seconds_in(now, since_) < kAlignMost) {
            stick_to(view, way, pad); // turn (and step) towards it
            break;
        }
        enter(State::combo, now);
        ++combos_;
        [[fallthrough]];
    case State::combo: {
        int length = 0;
        while (length < 4 && style.combo[length] != 0) ++length;
        // an attack has begun: the next press may come
        if (view.condition == Condition::attacking && view.action != attack_action_) {
            attack_action_ = view.action;
            ++attacks_;
            tap_at_ = now + kFirstTap;
        }
        if (attacks_ > 0 && view.condition != Condition::attacking) {
            enter(State::recover, now); // the chain has ended (the hunter recovers, or was hit)
            break;
        }
        if (attacks_ >= length) {
            enter(State::recover, now);
            break;
        }
        // The monster has moved out of the swings' way (the hunter cannot turn in an attack): no more presses, the
        // chain ends and the hunter goes after it again.
        if (attacks_ > 0 && (dist > swing_distance_ * kChainReach || std::abs(err) > kChainFacing)) {
            enter(State::recover, now);
            break;
        }
        if (attacks_ == 0 && seconds_in(now, since_) > kPressLost) {
            enter(State::recover, now); // no attack came of the presses (lost in another action)
            break;
        }
        // Taps of the next button, one every kTapEvery, until its attack begins: the game takes a press for the next
        // attack only in a part of the one before (its own window), as a player's rhythm finds it. The stick stays
        // still while the hunter faces the monster: with the stick pushed a press starts a moving attack (a lunge, a
        // drawing swing) that ends the chain; it points at the monster only to turn the hunter (and with the weapon
        // away, where the drawing swing is the opener).
        if (now < tap_until_) {
            pad.buttons = style.combo[attacks_];
        } else if (now >= tap_at_) {
            pad.buttons = style.combo[attacks_];
            tap_until_ = now + kPressTime;
            tap_at_ = now + kTapEvery;
        }
        if (!view.weapon_out || std::abs(err) > kTurnInCombo) stick_to(view, way, pad);
        break;
    }
    case State::recover:
        if (view.condition == Condition::free || seconds_in(now, since_) > kRecoverMost) {
            combo_over_ = true;
            enter(State::approach, now);
        }
        break;
    case State::disabled: break;
    }
    return pad;
}

} // namespace mhf::mhfu::fight
