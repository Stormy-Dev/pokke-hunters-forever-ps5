#pragma once

// The large monsters' health (docs/06-mhfu-module.md section 9): which of the quest's monsters get a row and what it
// says. Pure logic, without the game's memory (monster_health.cpp reads it).

#include "overlay/song_panel.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace mhf::mhfu {

// One entry of the game's table of the quest's monsters, as read.
struct MonsterSlot {
    std::uint32_t at = 0;  // the Monster* (0: an empty entry)
    std::uint8_t kind = 0; // its monster id (the wiki's)
    std::uint16_t health = 0, most = 0; // as stored (s16 in the game: a dead monster's may be below 0)
    std::uint16_t zone = 0;
};

// The table holds some small monsters too (a Blango has 80, an Anteka 62): a large monster has at least this much.
inline constexpr int kLargeMonsterHealth = 500;

// The name a row shows when the game's text has none for the monster.
inline constexpr const char *kUnnamedMonster = "Large monster";

// The rows to show: each large monster that lives in the hunter's zone, in the table's order, each once. A health past
// the most is a negative one (the monster is dead). `names` by monster id (empty: no name, see kUnnamedMonster).
[[nodiscard]] std::vector<overlay::MonsterHealth> monster_health_rows(std::span<const MonsterSlot> slots, std::uint16_t hunter_zone,
                                                                      std::span<const std::string> names);

} // namespace mhf::mhfu
