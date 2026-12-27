#pragma once

// The fighting bot of the test autopilot in the game (fight_bot_logic.hpp is the bot itself): reads one hunter, its
// monster and the camera from the game's memory, tells the bot what the hunter is doing, and ends a condition the bot
// has shown long enough. One FightDriver drives one hunter; player 1's is main.cpp's (MHF_FIGHT).
//
// The hunter's action (found 2026-12-13 in the US release, ULUS10391, by tracing it through fights and looking at the
// pictures; docs/06-mhfu-module.md names +0x298 and +0x299 for the farm): a group (u8 at +0x298) and a step in it (u8
// at +0x299), and a stage inside the step (u8 at +0x1D5, 0 as the step begins); the game starts a step by writing the
// two and clearing +0x1D5..+0x1D7.
//   group 0: on the hunter's own feet. Step 0 standing, 1 walking with the weapon away, 3 walking with it out (free);
//            4 drawing the weapon, 9 landing or getting up, others (a roll, ...) the hunter's own actions.
//   group 1: an action with the weapon out: the attacks (long sword 4, 20, 24 one after another, 12 drawing with a
//            swing), putting it away.
//   group 2: the monster's doing: step 2 and 5 thrown (flying, lying, getting up: the stage 1, 2, 3), 19 dizzy
//            (the stars). The other steps were not seen (roars, wind and tremors: the save's hunter has the skills
//            against them); one that lasts is taken for a condition that holds the hunter.

#include "fight_bot_logic.hpp"
#include "mhf/psp/runtime.hpp"

#include <cstdint>

namespace mhf::mhfu {

struct FightFrame {
    std::uint32_t player = 0;  // the hunter's Player
    std::uint32_t monster = 0; // the monster fought
    std::uint32_t camera = 0;  // the hunter's camera control (its yaw at +0x80), 0 when not known
    std::uint32_t view = 0;    // the camera drawn, looking at the hunter (its eye and target), 0 when not known
    double game_seconds = 0.0; // logic frames / 30
    long damage = 0;           // all damage the monsters have taken so far (only goes up): judges each combo
    // A giant monster's bones in world space (4x4 float matrices, the place in the last row), 0 when not known: the
    // bot aims at the nearest one at the height of a swing (a leg) rather than at the monster's middle, high above.
    std::uint32_t bones = 0;
    std::uint32_t bone_count = 0;
};

// The bones of a giant monster (found 2026-12-13 in the US release with Shen Gaoren, quest 2225): the task overlay's
// word kTaskGiantBones after its large monsters' table points at a block whose 0x210th byte starts 4x4 world matrices,
// one per bone, the bone's place at +48 (row 4, w 1.0), the first at the monster's own place. Only Shen Gaoren was
// seen; Kirin and Teostra leave the word 0. The count: matrices one after another while they look like matrices.
constexpr std::uint32_t kTaskGiantBones = 0x70;    // from the large monsters' table (main.cpp kTaskLargeMonsters)
constexpr std::uint32_t kGiantBonesFirst = 0x210;  // the first matrix in the block
constexpr std::uint32_t kGiantBonesMost = 96;
// The matrices of a giant monster's bones from the word at `table` + kTaskGiantBones, when they are there and the
// first sits at the monster's place: the first matrix's address and their count (0, 0 when not).
void giant_bones(const psprecomp::GuestMemory &memory, std::uint32_t table, std::uint32_t monster, std::uint32_t &first,
                 std::uint32_t &count);

class FightDriver {
public:
    explicit FightDriver(fight::FightBotSettings settings = {}) : bot_(settings) {}

    // One logic frame: the pad the hunter holds now. Ends a condition in memory when the bot asks for it.
    fight::FightPad frame(psprecomp::GuestMemory &memory, const FightFrame &frame);
    // One logic frame of walking to (x, z) instead (FightBot::travel): the frame's monster is not looked at.
    fight::FightPad travel(const psprecomp::GuestMemory &memory, const FightFrame &frame, float x, float z);

    [[nodiscard]] const fight::FightBot &bot() const { return bot_; }
    [[nodiscard]] int combos_landed() const { return landed_; }
    [[nodiscard]] int combos_missed() const { return missed_; }
    [[nodiscard]] fight::Condition condition() const { return condition_; }
    [[nodiscard]] fight::Weapon weapon() const { return weapon_; }
    [[nodiscard]] int aimed_bone() const { return aimed_bone_; }

private:
    // The hunter (its condition, weapon) and the camera, as the bot sees them; no target yet.
    fight::FightView hunter_view(const psprecomp::GuestMemory &memory, const FightFrame &frame);

    fight::FightBot bot_;
    fight::Condition condition_ = fight::Condition::free;
    fight::Weapon weapon_ = fight::Weapon::unknown;
    int aimed_bone_ = -1; // the bone aimed at, -1 the monster's middle
    std::uint32_t monster_ = 0; // the monster of the last frame
    std::uint32_t action_ = 0xFFFFFFFFu;
    double action_since_ = 0.0;
    long damage_at_combo_ = 0;
    fight::FightBot::State last_state_ = fight::FightBot::State::approach;
    int landed_ = 0, missed_ = 0;
};

} // namespace mhf::mhfu
