#include "fight_bot.hpp"

#include "mhfu_region_data.hpp" // generated from this release's regions/<disc>/symbols.toml [data]

#include <algorithm>
#include <bit>
#include <cmath>

namespace mhf::mhfu {
namespace {

namespace region = psp::generated::mhfu_region_data;
using fight::Condition;

constexpr std::uint32_t kPlayerYaw = 0x1F4;           // u16: where the hunter faces
constexpr std::uint32_t kPlayerPosition = 0x200;      // f32 x, y, z
constexpr std::uint32_t kPlayerActionGroup = 0x298, kPlayerActionStep = 0x299; // u8, u8 (fight_bot.hpp)
constexpr std::uint32_t kPlayerActionStage = 0x1D5;   // u8[3]: the step's own state, cleared as a step begins
constexpr std::uint32_t kPlayerStance = 0x410;        // u8: kWeaponOut while the weapon is out (gathering.cpp)
constexpr std::uint8_t kWeaponOut = 0x08;
constexpr std::uint32_t kPlayerWeapon = 0x4E8;        // the hunter's weapon: u8 type at +1 (5 blademaster), u16 id at +2
constexpr std::uint8_t kBlademasterWeapon = 5;
constexpr std::uint32_t kWeaponInfoSize = 24;         // mh_blademaster_weapons: model id u16 at +0
constexpr std::uint32_t kWeaponClasses = 11;
constexpr std::uint32_t kCameraYaw = 0x80;            // u16 in the camera: from what it looks at to the eye (L puts it
                                                      // at the hunter's yaw + 32768: behind the hunter)
constexpr std::uint8_t kGroupOwn = 0, kGroupWeapon = 1, kGroupMonster = 2;
constexpr std::uint8_t kStepWeaponRecovery = 1;
constexpr std::uint8_t kStepThrownBack = 2, kStepThrown = 5, kStepDizzy = 19;
constexpr double kHeldAfter = 1.0; // a step of group 2 not known that lasts this long holds the hunter

constexpr std::uint32_t kViewEye = 2880, kViewTarget = 2896; // in the camera drawn (main.cpp's director camera)
constexpr float kBoneLowest = -60.0f, kBoneHighest = 260.0f; // above the hunter's feet: what a swing reaches
constexpr float kBoneSize = 60.0f; // a leg's half thickness, roughly
constexpr float kBoneAwayFromMiddle = 200.0f;
constexpr float kBoneChangeNearer = 0.6f, kBoneChangeBy = 200.0f; // another leg only when this much nearer

fight::Weapon weapon_of(const psprecomp::GuestMemory &m, std::uint32_t player) {
    if constexpr (region::mh_blademaster_weapons.has_value() && region::mh_weapon_model_classes.has_value()) {
        if (m.load8(player + kPlayerWeapon + 1) != kBlademasterWeapon) return fight::Weapon::unknown;
        const std::uint32_t weapon = *region::mh_blademaster_weapons + m.load16(player + kPlayerWeapon + 2) * kWeaponInfoSize;
        if (!m.contains(weapon, kWeaponInfoSize)) return fight::Weapon::unknown;
        const std::uint8_t c = m.load8(*region::mh_weapon_model_classes + m.load16(weapon));
        return c < kWeaponClasses ? static_cast<fight::Weapon>(c) : fight::Weapon::unknown;
    } else {
        (void)m;
        (void)player;
        return fight::Weapon::unknown;
    }
}

Condition condition_of(std::uint8_t group, std::uint8_t step, double lasted) {
    switch (group) {
    case kGroupOwn:
        return step == 0 || step == 1 || step == 3 ? Condition::free : Condition::recovering;
    case kGroupWeapon:
        // step 1 follows a drawing swing for a second or two (its recovery, seen with the long sword)
        return step == kStepWeaponRecovery ? Condition::recovering : Condition::attacking;
    case kGroupMonster:
        if (step == kStepThrown || step == kStepThrownBack) return Condition::thrown;
        if (step == kStepDizzy) return Condition::stunned;
        return lasted >= kHeldAfter ? Condition::held : Condition::hit;
    default:
        return Condition::other;
    }
}

} // namespace

void giant_bones(const psprecomp::GuestMemory &m, std::uint32_t table, std::uint32_t monster, std::uint32_t &first,
                 std::uint32_t &count) {
    first = count = 0;
    const std::uint32_t block = m.load32(table + kTaskGiantBones);
    if (block == 0 || !m.contains(block + kGiantBonesFirst, 64)) return;
    const auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(m.load32(a)); };
    const std::uint32_t at = block + kGiantBonesFirst;
    // the first bone at the monster's place (a frame behind it at most): the block is this monster's
    if (std::abs(f32(at + 48) - f32(monster + kPlayerPosition)) > 50.0f ||
        std::abs(f32(at + 56) - f32(monster + kPlayerPosition + 8)) > 50.0f)
        return;
    std::uint32_t n = 0;
    while (n < kGiantBonesMost && m.contains(at + n * 64, 64) && f32(at + n * 64 + 60) == 1.0f && f32(at + n * 64 + 12) == 0.0f)
        ++n;
    first = at;
    count = n;
}

fight::FightView FightDriver::hunter_view(const psprecomp::GuestMemory &m, const FightFrame &f) {
    const std::uint32_t p = f.player;
    const auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(m.load32(a)); };
    const std::uint8_t group = m.load8(p + kPlayerActionGroup), step = m.load8(p + kPlayerActionStep);
    const std::uint32_t action = static_cast<std::uint32_t>(group) << 8 | step;
    if (action != action_) action_ = action, action_since_ = f.game_seconds;
    condition_ = condition_of(group, step, f.game_seconds - action_since_);
    weapon_ = weapon_of(m, p);

    fight::FightView view;
    view.now = f.game_seconds;
    view.x = f32(p + kPlayerPosition);
    view.z = f32(p + kPlayerPosition + 8);
    view.facing = m.load16(p + kPlayerYaw);
    view.condition = condition_;
    view.action = action;
    view.weapon_out = (m.load8(p + kPlayerStance) & kWeaponOut) != 0;
    view.weapon = weapon_;
    // The stick goes by the view drawn: the yaw from its target to its eye (the copies the view matrix is made from).
    // Without it the camera control's yaw, which the view follows (but not when another view is drawn, the director's).
    if (f.view != 0 && m.contains(f.view + kViewEye, kViewTarget + 12 - kViewEye)) {
        const float dx = f32(f.view + kViewEye) - f32(f.view + kViewTarget);
        const float dz = f32(f.view + kViewEye + 8) - f32(f.view + kViewTarget + 8);
        if (dx * dx + dz * dz > 1.0f) {
            view.camera_known = true;
            view.camera = fight::angle_towards(0.0f, 0.0f, dx, dz);
        }
    }
    if (!view.camera_known && f.camera != 0 && m.contains(f.camera + kCameraYaw, 2)) {
        view.camera_known = true;
        view.camera = m.load16(f.camera + kCameraYaw);
    }
    return view;
}

fight::FightPad FightDriver::frame(psprecomp::GuestMemory &m, const FightFrame &f) {
    const std::uint32_t p = f.player;
    const auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(m.load32(a)); };
    fight::FightView view = hunter_view(m, f);
    view.target_x = f32(f.monster + kPlayerPosition);
    view.target_z = f32(f.monster + kPlayerPosition + 8);
    // A giant monster: a bone at a swing's height away from the middle (a leg), the nearest to the hunter. Never the
    // middle while bones are known (under the belly a swing reaches nothing); the leg aimed at is kept while the bot
    // fights there, and changed for another only while walking, when that one is much nearer.
    if (f.monster != monster_) monster_ = f.monster, aimed_bone_ = -1;
    if (f.bones == 0 || f.bone_count < 3) {
        aimed_bone_ = -1;
    } else {
        const float feet = f32(p + kPlayerPosition + 4);
        const float middle_x = view.target_x, middle_z = view.target_z;
        // how good bone i is to walk to: its distance from the hunter, more for one out of a swing's height; < 0 unfit
        const auto cost = [&](std::uint32_t i) {
            const std::uint32_t b = f.bones + i * 64 + 48;
            const float bx = f32(b), by = f32(b + 4) - feet, bz = f32(b + 8);
            if (std::hypot(bx - middle_x, bz - middle_z) < kBoneAwayFromMiddle) return -1.0f; // the root, under the body
            const float out_of_reach = by < kBoneLowest ? kBoneLowest - by : by > kBoneHighest ? by - kBoneHighest : 0.0f;
            return std::hypot(bx - view.x, bz - view.z) + 3.0f * out_of_reach;
        };
        int best = -1;
        float best_cost = 0.0f;
        for (std::uint32_t i = 2; i < f.bone_count; ++i) { // 0 and 1: at the monster's own place
            const float c = cost(i);
            if (c >= 0.0f && (best < 0 || c < best_cost)) best = static_cast<int>(i), best_cost = c;
        }
        const bool walking = bot_.state() == fight::FightBot::State::approach;
        const float kept = aimed_bone_ >= 2 && static_cast<std::uint32_t>(aimed_bone_) < f.bone_count
                               ? cost(static_cast<std::uint32_t>(aimed_bone_)) : -1.0f;
        if (kept < 0.0f || (walking && best >= 0 && best_cost < kept * kBoneChangeNearer && kept - best_cost > kBoneChangeBy))
            aimed_bone_ = best;
        if (aimed_bone_ < 0) aimed_bone_ = 2; // none away from the middle: still not the root
        const std::uint32_t b = f.bones + static_cast<std::uint32_t>(aimed_bone_) * 64 + 48;
        view.target_x = f32(b);
        view.target_z = f32(b + 8);
        view.target_size = kBoneSize;
    }
    fight::FightPad pad = bot_.update(view);
    // A combo starts: the damage so far; it is over: whether the monsters lost any since.
    if (bot_.state() == fight::FightBot::State::combo && last_state_ != fight::FightBot::State::combo) damage_at_combo_ = f.damage;
    if (bot_.combo_over()) {
        const bool landed = f.damage > damage_at_combo_;
        bot_.combo_result(landed);
        ++(landed ? landed_ : missed_);
    }
    last_state_ = bot_.state();
    if (pad.end_condition) {
        // Back on the feet, as the game starts a step: standing (group 0, step 0), its stage from the start.
        m.store8(p + kPlayerActionGroup, kGroupOwn);
        m.store8(p + kPlayerActionStep, 0);
        for (std::uint32_t i = 0; i < 3; ++i) m.store8(p + kPlayerActionStage + i, 0);
    }
    return pad;
}

fight::FightPad FightDriver::travel(const psprecomp::GuestMemory &m, const FightFrame &f, float x, float z) {
    const fight::FightView view = hunter_view(m, f);
    last_state_ = fight::FightBot::State::approach;
    return bot_.travel(view, x, z);
}

} // namespace mhf::mhfu
