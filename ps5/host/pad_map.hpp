#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
// The DualSense as MHForever's host sees it: a scePad sample mapped to host::GamepadState through the player's
// PadBindings, whose sources are SDL gamepad names ("south", "left_trigger", ...). Pure, so it is tested on the PC.
//
// The PS button and Create belong to the system and never reach a title, so the touchpad stands in for them: a click on
// its right half is "guide" (MHForever's in-game menu), on its left half "back" (the PSP's Select).

#include "host/host.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace mhf::ps5 {

// scePad button bits (PS5_RetroArch input_ps5.cpp, verified on hardware by openmcm2-ps5).
namespace pad_bits {
inline constexpr std::uint32_t kL3 = 0x0000'0002, kR3 = 0x0000'0004, kOptions = 0x0000'0008;
inline constexpr std::uint32_t kUp = 0x0000'0010, kRight = 0x0000'0020, kDown = 0x0000'0040, kLeft = 0x0000'0080;
inline constexpr std::uint32_t kL2 = 0x0000'0100, kR2 = 0x0000'0200, kL1 = 0x0000'0400, kR1 = 0x0000'0800;
inline constexpr std::uint32_t kTriangle = 0x0000'1000, kCircle = 0x0000'2000, kCross = 0x0000'4000,
                               kSquare = 0x0000'8000;
inline constexpr std::uint32_t kTouchpad = 0x0010'0000;
inline constexpr std::uint32_t kIntercepted = 0x8000'0000; // the system holds the pad (its overlay is up)
} // namespace pad_bits

// The DualSense touchpad's width in its own units (the halves are split at the middle).
inline constexpr int kTouchpadWidth = 1920;

struct PadSample {
    std::uint32_t buttons{};
    std::uint8_t left_x{128}, left_y{128}, right_x{128}, right_y{128}; // 0..255, Y grows downwards
    std::uint8_t left_trigger{}, right_trigger{};
    std::uint8_t touch_count{};
    std::uint16_t touch_x{};
    bool connected{};
};

// Whether one source ("south", "left_trigger", ...) is pressed in the sample. Unknown names are never pressed.
[[nodiscard]] bool source_pressed(const PadSample &sample, std::string_view source);
// A binding: one source or several joined with '+' (any of them presses it); empty is never pressed.
[[nodiscard]] bool binding_pressed(const PadSample &sample, std::string_view binding);
// The sources pressed in `now` that were not in `before` (rebinding: the next button the player presses). Every name
// source_pressed knows except "guide" (the touchpad's right half opens and closes the menu, so it can always cancel).
[[nodiscard]] std::vector<std::string_view> newly_pressed(const PadSample &before, const PadSample &now);
// The whole pad. Inside the stick's dead zone the axes are 0; the system's overlay (kIntercepted) gives an idle pad.
[[nodiscard]] host::GamepadState map_pad(const PadSample &sample, const host::PadBindings &bindings);

} // namespace mhf::ps5
