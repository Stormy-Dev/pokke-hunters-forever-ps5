// The large monsters' health (games/mhfu/host/monster_health_logic.hpp): which monsters get a row and their names.
// Made-up monsters and names: no game data.

#include "check.hpp"
#include "monster_health_logic.hpp"

#include <string>
#include <vector>

using namespace mhf::mhfu;

int main() {
    const std::vector<std::string> names = {"", "Alpha", "", "Gamma"};

    // Two large monsters in the hunter's zone, in the table's order, with their names.
    std::vector<MonsterSlot> slots = {{0x100, 1, 1500, 2000, 4}, {0x200, 3, 3000, 3000, 4}, {0, 0, 0, 0, 0}};
    auto rows = monster_health_rows(slots, 4, names);
    MHF_CHECK(rows.size() == 2);
    MHF_CHECK((rows[0] == mhf::overlay::MonsterHealth{"Alpha", 1500, 2000}));
    MHF_CHECK((rows[1] == mhf::overlay::MonsterHealth{"Gamma", 3000, 3000}));

    // One in another zone: left out.
    slots[1].zone = 5;
    rows = monster_health_rows(slots, 4, names);
    MHF_CHECK(rows.size() == 1 && rows[0].name == "Alpha");

    // Small monsters, dead ones (0, or below 0 as the game's s16 is read: past the most) and empty entries: left out.
    slots = {{0x100, 1, 80, 80, 4}, {0x200, 1, 0, 2000, 4}, {0x300, 1, 0xFFF6, 2000, 4}, {0, 1, 100, 2000, 4}};
    MHF_CHECK(monster_health_rows(slots, 4, names).empty());
    // Exactly the large monsters' least is large; one below is not.
    slots = {{0x100, 1, 10, kLargeMonsterHealth, 4}, {0x200, 1, 10, kLargeMonsterHealth - 1, 4}};
    MHF_CHECK(monster_health_rows(slots, 4, names).size() == 1);

    // The same monster twice in the table: one row.
    slots = {{0x100, 1, 700, 900, 2}, {0x100, 1, 700, 900, 2}};
    MHF_CHECK(monster_health_rows(slots, 2, names).size() == 1);

    // No name in the game's text (or no text at all): the generic one.
    slots = {{0x100, 2, 700, 900, 2}, {0x200, 77, 700, 900, 2}};
    rows = monster_health_rows(slots, 2, names);
    MHF_CHECK(rows.size() == 2 && rows[0].name == kUnnamedMonster && rows[1].name == kUnnamedMonster);
    MHF_CHECK(monster_health_rows(slots, 2, {}).size() == 2);
    return 0;
}
