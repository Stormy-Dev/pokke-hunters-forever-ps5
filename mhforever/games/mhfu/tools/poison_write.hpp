#pragma once

// Finds where the quest's code takes the poison's damage from a monster's HP, for two read-only observations around it
// (host/damage/hud.hpp). The place differs between releases and is found by what the code does, never carried over.

#include <cstdint>
#include <optional>
#include <span>

namespace mhf::mhfu {

struct PoisonWrite {
    std::size_t index = 0;  // of the instruction that stores the HP
    unsigned monster = 0;   // the register with the monster
    bool operator==(const PoisonWrite &) const = default;
};
// Nothing when there is none, or more than one that looks like it.
[[nodiscard]] std::optional<PoisonWrite> find_poison_write(std::span<const std::uint32_t> code);

} // namespace mhf::mhfu
