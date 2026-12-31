// Which of the game's own draws an HDR display shows brighter than white, beside the flames drawn anew: light the game adds to
// the scene (a monster's fire, explosions, lightning, sparks, a weapon's gleam). Pure, so the tests use it without a GPU.
#pragma once

#include "backend.hpp"

#include <cstdint>
#include <unordered_set>

namespace mhf::psp::hdr {

struct EffectDraw {
    bool through{}, clear{}, skinned{}, textured{};
    bool adds{};           // blended by adding to all of what is there
    bool haze{}, moving{true}; // as the shadows know its texture (Planner::tags, Planner::moving)
    std::uint64_t tex_hash{};
    std::uint32_t layer{gpu::DrawInfo::kNoLayer};
};

class Effects {
public:
    // Told of every batch. The game sorts what it draws into layers: characters and what they hold in 5, effects from 6 on. The
    // map's own light there (water, shafts of light) is in the picture from its first moments, after a pause without any 3D
    // while the zone loads: those textures never glow.
    bool glows(const EffectDraw &d, std::uint64_t flip) {
        if (d.through || d.clear) return false;
        if (!any_ || flip - last_ > kPause) {
            began_ = flip;
            maps_own_.clear();
        }
        any_ = true;
        last_ = flip;
        if (d.layer == gpu::DrawInfo::kNoLayer || d.layer < 5u || !d.textured || d.skinned || !d.adds) return false;
        if (flip - began_ < kFirst && d.tex_hash != 0) maps_own_.insert(d.tex_hash);
        return !d.haze && d.moving && !maps_own_.contains(d.tex_hash);
    }

    static constexpr std::uint64_t kPause = 5, kFirst = 20; // flips

private:
    std::unordered_set<std::uint64_t> maps_own_;
    std::uint64_t began_{}, last_{};
    bool any_{};
};

} // namespace mhf::psp::hdr
