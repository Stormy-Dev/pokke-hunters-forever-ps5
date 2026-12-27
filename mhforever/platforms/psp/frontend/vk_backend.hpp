#pragma once

// Vulkan drawing for the GE (docs/05-runtime-hle.md §6, issue #216), next to the OpenGL renderer (gl_backend.hpp), which
// stays the default. Same model: every framebuffer the game renders into is a render target at the internal resolution,
// and the displayed one is shown in the window.
//
// The core of the GE's drawing: render targets, textures and palettes, blending, depth, alpha test, fog, scissor, block
// transfers, render to texture and the screen copy games read back, with the system dialogs and the in-game menu drawn
// over the picture, frame interpolation (its renderer-free part in interpolation_replay.hpp), widescreen and the HUD
// size as the OpenGL renderer places them (hud_layout.hpp), SMAA and the in-game menu's blurred background, and texture
// packs and HD text as it draws them (texture_replacer.hpp, hd_text.hpp), projected shadows as it works them out
// (shadow_planner.hpp), and whether a flip drew the quest HUD (LiveSettings::quest_hud: the hunting horn's songs are
// shown over it): every enhancement the OpenGL renderer has. Runs on the GE thread, like the OpenGL renderer.

#include "backend.hpp"
#include "gl_backend.hpp" // OverlayImage, LiveSettings
#include "texture_filter.hpp"
#include "vk_present.hpp"

#include "psprecomp/guest_memory.hpp"

#include <memory>

namespace mhf::psp {

// Returns nullptr (after logging why) when the renderer cannot start. `context` and `target` (where its pictures go: the
// window's vk::Presenter, or a vk::ViewTarget in split screen; nullptr draws off screen) belong to the caller and must
// outlive the renderer, which may share the context with other renderers on other threads. `scale` is the internal resolution
// multiplier (1 = the original 480x272). `live` (optional) is read every draw, as by the OpenGL renderer. `target_fps`
// (enhancement) is the output rate, a whole multiple of the game's 30 fps up to 180 (rounded), the pictures in between
// interpolated; MHF_FPS overrides it.
std::unique_ptr<gpu::Backend> make_vulkan_backend(vk::Context &context, vk::PictureTarget *target, int scale,
                                                  psprecomp::GuestMemory &memory,
                                                  TextureFilter texture_filter = TextureFilter::Auto,
                                                  OverlayImage *overlay = nullptr, LiveSettings *live = nullptr,
                                                  int target_fps = 30);

} // namespace mhf::psp
