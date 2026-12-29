// The looks --graphics-presets offers in the in-game menu (Frontend::offer_graphics_presets), for a console that draws all of
// it at 4K: the modern picture, the game's own look drawn sharp and smooth, and the PSP's picture. Only what the picture is
// made of: never the HUD's size, the sound, the controls or what helps the player.
#pragma once

#include "psp_frontend.hpp"

#include <vector>

namespace mhf::mhfu {

inline std::vector<mhf::psp::Frontend::GraphicsPreset> graphics_presets() {
    mhf::psp::Frontend::GraphicsPreset enhanced;
    enhanced.name = "Enhanced";
    enhanced.detail = "The modern picture: 4K, 120 fps, shadows and every effect.";
    enhanced.scale = 8;
    enhanced.fps = 120;
    enhanced.widescreen = enhanced.smaa = enhanced.fire = enhanced.texture_pack = enhanced.shadows = true;
    enhanced.game_options = {{"villageDrawDistance", 400}};

    mhf::psp::Frontend::GraphicsPreset classic;
    classic.name = "Classic HD";
    classic.detail = "The original look, sharp and smooth: 4K, 120 fps.";
    classic.scale = 8;
    classic.fps = 120;
    classic.widescreen = classic.smaa = true;
    classic.game_options = {{"villageDrawDistance", 100}};

    mhf::psp::Frontend::GraphicsPreset original;
    original.name = "Original";
    original.detail = "As on the PSP: 480 \xC3\x97 272 at 30 fps.";
    original.scale = 1;
    original.fps = 30;
    original.game_options = {{"villageDrawDistance", 100}};
    return {enhanced, classic, original};
}

} // namespace mhf::mhfu
