#include "poison_write.hpp"

#include <algorithm>

namespace mhf::mhfu {
namespace {

constexpr std::uint32_t kHp = 0x2E4, kTimer = 0x452, kDuration = 0x454; // in the monster

constexpr std::uint32_t op(std::uint32_t w) { return w >> 26u; }
constexpr std::uint32_t base(std::uint32_t w) { return w >> 21u & 31u; }
constexpr std::uint32_t offset(std::uint32_t w) { return w & 0xFFFFu; }

bool transfer(std::uint32_t w) {
    const std::uint32_t o = op(w), function = w & 63u;
    return (o >= 1 && o <= 7) || (o >= 20 && o <= 23) || (o == 0 && (function == 8 || function == 9)) || (o >= 16 && o <= 18 && base(w) == 8);
}

// A return or a new stack frame ends the search around the store.
bool boundary(std::uint32_t w) { return w == 0x03E00008u || (w >> 16u == 0x27BDu && (w & 0x8000u) != 0); }

} // namespace

std::optional<PoisonWrite> find_poison_write(std::span<const std::uint32_t> code) {
    std::optional<PoisonWrite> found;
    for (std::size_t i = 1; i + 1 < code.size(); ++i) {
        if (op(code[i]) != 41 || offset(code[i]) != kHp) continue;
        const std::uint32_t monster = base(code[i]);
        if (monster < 2 || (monster > 25 && monster != 30) || transfer(code[i - 1])) continue;
        // A normal hit writes the same field. Around this one the timer, the countdown and the HP are read through the same
        // register, and the timer is stored.
        std::size_t start = i > 180 ? i - 180 : 0, end = std::min(code.size(), i + 141);
        for (std::size_t j = i; j-- > start;) {
            if (boundary(code[j])) {
                start = j + 1;
                break;
            }
        }
        for (std::size_t j = i + 1; j < end; ++j) {
            if (boundary(code[j])) {
                end = j;
                break;
            }
        }
        const auto any = [&](std::size_t from, std::size_t to, auto is) {
            return std::any_of(code.begin() + static_cast<std::ptrdiff_t>(from), code.begin() + static_cast<std::ptrdiff_t>(to), is);
        };
        const auto loads = [&](std::uint32_t field) {
            return [=](std::uint32_t w) { return (op(w) == 33 || op(w) == 37) && base(w) == monster && offset(w) == field; };
        };
        if (!any(start, end, loads(kTimer)) || !any(start, end, loads(kDuration))) continue;
        if (!any(start, end, [&](std::uint32_t w) { return op(w) == 41 && base(w) == monster && offset(w) == kTimer; })) continue;
        if (!any(std::max(start, i > 48 ? i - 48 : 0), i, loads(kHp))) continue;
        if (!any(std::max(start, i > 32 ? i - 32 : 0), i, [](std::uint32_t w) { return op(w) == 0 && ((w & 63u) == 34 || (w & 63u) == 35); })) continue;
        if (found) return std::nullopt;
        found = PoisonWrite{i, monster};
    }
    return found;
}

} // namespace mhf::mhfu
