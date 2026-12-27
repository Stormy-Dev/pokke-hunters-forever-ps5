#pragma once

// Which piece of the hunter was which in the flip before. The game writes all of the hunter's pieces to one place in memory, a few
// points at a time, so hundreds of them look alike (address and count), and the nearest of them was often a neighbour: the
// hunter's own shadow in the in-between pictures was that of a torn figure, light specks 30 times a second. They are drawn in
// the same order every flip, though.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace mhf::psp::shadow {

// For each piece now (by what tells it from others) the one before it stands for, or -1: the same from the first on, and the
// same from the last on; what lies between, where pieces came or went, has none.
[[nodiscard]] inline std::vector<std::int32_t> pair_in_order(std::span<const std::uint64_t> now, std::span<const std::uint64_t> before) {
    std::vector<std::int32_t> pairs(now.size(), -1);
    const std::size_t least = std::min(now.size(), before.size());
    std::size_t first = 0, last = 0;
    while (first < least && now[first] == before[first]) {
        pairs[first] = static_cast<std::int32_t>(first);
        ++first;
    }
    while (last < least - first && now[now.size() - 1 - last] == before[before.size() - 1 - last]) {
        pairs[now.size() - 1 - last] = static_cast<std::int32_t>(before.size() - 1 - last);
        ++last;
    }
    return pairs;
}

} // namespace mhf::psp::shadow
