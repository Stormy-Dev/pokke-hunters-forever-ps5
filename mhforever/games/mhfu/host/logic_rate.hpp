#pragma once

// A higher logic frame rate (--logic-fps 60 or 120; docs/06-mhfu-module.md section 9): the game's own logic runs 2 or
// 4 times per PSP frame pair instead of once, so every picture is a frame the game worked out, not one made up in
// between. Freedom Unite paces its logic by vblanks (a vblank handler shows a picture and wakes the main loop every
// second vblank), so the PSP's vblanks come `factor` times as often while a village or a quest runs (lobby_task.ovl,
// game_task.ovl); everything else (title, menus, movies) keeps 30 fps. What the game counts in frames is then made
// `factor` times smaller: animation playback in the motion update, and the timers and frame counts of the 60 fps patch
// for Portable 2nd G (LunaMoo, 2015) as ported to Freedom Unite by Madwig (2020), found again in each release.

#include "mhf/psp/runtime.hpp"

#include <cstdint>

namespace mhf::mhfu::logic_rate {

// Switches the higher rate on before the game starts: `fps` is 60 or 120 (30: off). Registers the region map's call
// patches and switches its patches for that rate on. False (and nothing changed) when the rate is not offered.
bool enable(psp::Runtime &rt, int fps);

// Each game (runtime) keeps its own rate, frame count and carried shares: several can run side by side in one process.

// The factor in use (1: off).
[[nodiscard]] unsigned factor(psp::Runtime &rt);

// Once per game frame (the game's wait for its drawing): the logic frame count.
void frame_done(psp::Runtime &rt);

// After an overlay is activated: the vblank rate for the main task now loaded.
void overlay_changed(psp::Runtime &rt);

// The camera's turn this frame (the d-pad's fixed amount, or the analog camera's), divided over the frames.
[[nodiscard]] std::int32_t camera_turn(psp::Runtime &rt, std::int32_t amount);

} // namespace mhf::mhfu::logic_rate
