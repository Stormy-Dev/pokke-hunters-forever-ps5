#include "monster_health_logic.hpp"

#include <algorithm>

namespace mhf::mhfu {

std::vector<overlay::MonsterHealth> monster_health_rows(std::span<const MonsterSlot> slots, std::uint16_t hunter_zone,
                                                        std::span<const std::string> names) {
    std::vector<overlay::MonsterHealth> rows;
    std::vector<std::uint32_t> seen;
    for (const MonsterSlot &s : slots) {
        if (s.at == 0 || std::ranges::find(seen, s.at) != seen.end()) continue;
        seen.push_back(s.at);
        if (s.most < kLargeMonsterHealth || s.health == 0 || s.health > s.most || s.zone != hunter_zone) continue;
        const bool named = s.kind < names.size() && !names[s.kind].empty();
        rows.push_back({named ? names[s.kind] : std::string(kUnnamedMonster), s.health, s.most});
    }
    return rows;
}

} // namespace mhf::mhfu
