#pragma once

// The game's pictures behind its menus and loading screens, each one texture drawn over the whole screen. Those that hold
// no title or text of their own can fill a view wider than the PSP's screen: scaled up in shape, their top and bottom
// cut off, with what the game draws over them kept whole (hud_layout.hpp). A game names them by backdrop_hash
// (LiveSettings::backdrops); any other keeps the PSP's shape.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

namespace mhf::psp {

enum class Backdrop : std::uint8_t {
    none,
    picture, // a scene or a plain surface: shown around its middle
    map,     // the loading screen's map: "Now Loading" comes from the same texture, and marks lie on it
};

// A texture's own bytes, wherever the game has loaded it: its size and up to 256 rows. Not the rest of a
// 512-tall texture, which can hold what was in memory before, and not the palette.
inline std::uint64_t backdrop_hash(std::uint32_t width, std::uint32_t height, std::span<const std::uint8_t> texels) {
    constexpr std::uint64_t kPrime = 0x100000001B3ull;
    std::uint64_t h = (0xCBF29CE484222325ull ^ ((std::uint64_t{width} << 32u) | height)) * kPrime;
    for (std::size_t i = 0; i + 8u <= texels.size(); i += 8u) {
        std::uint64_t v;
        std::memcpy(&v, texels.data() + i, 8);
        h = (h ^ v) * kPrime;
        h ^= h >> 32u;
    }
    return h;
}

// What a texture is, for a game that named its backdrops. `ge`: gpu::Ge, `info`: its texture_info().
template <typename Ge, typename Info>
Backdrop backdrop_of(const Ge &ge, const Info &info, const std::vector<std::pair<std::uint64_t, Backdrop>> &known, bool log) {
    // As large as a screen, or drawn larger over one.
    if ((known.empty() && !log) || info.width < 256u || info.height < 256u) return Backdrop::none;
    const std::uint32_t bytes = info.bytes / info.height * 256u;
    const std::uint8_t *texels = ge.guest_bytes(info.address, bytes);
    if (texels == nullptr) return Backdrop::none;
    const std::uint64_t hash = backdrop_hash(info.width, info.height, {texels, bytes});
    const auto found = std::find_if(known.begin(), known.end(), [&](const auto &k) { return k.first == hash; });
    const Backdrop kind = found != known.end() ? found->second : Backdrop::none;
    if (log) {
        std::fprintf(stderr, "[backdrop] %08X %ux%u format %u 0x%016llX %s\n", static_cast<unsigned>(info.address), static_cast<unsigned>(info.width),
                     static_cast<unsigned>(info.height), static_cast<unsigned>(info.format), static_cast<unsigned long long>(hash),
                     kind == Backdrop::map ? "map" : kind == Backdrop::picture ? "picture" : "-");
    }
    return kind;
}

} // namespace mhf::psp
