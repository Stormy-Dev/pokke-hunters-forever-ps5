// SPDX-License-Identifier: GPL-3.0-or-later
#include "pad_map.hpp"

#include <cmath>

namespace mhf::ps5 {

namespace {

constexpr std::uint8_t kTriggerPressed = 96; // of 255: a trigger counts as a button past this much of its travel
constexpr float kDeadZone = 0.12f;

bool touch_click(const PadSample &s, bool right_half) {
    if ((s.buttons & pad_bits::kTouchpad) == 0) return false;
    // A click without a finger seen (it can be pressed at its very edge) counts as the right half: the menu.
    if (s.touch_count == 0) return right_half;
    return (s.touch_x >= kTouchpadWidth / 2) == right_half;
}

float axis(std::uint8_t v) {
    const float f = (static_cast<float>(v) - 128.0f) / 127.0f;
    if (std::fabs(f) < kDeadZone) return 0.0f;
    return f < -1.0f ? -1.0f : (f > 1.0f ? 1.0f : f);
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

} // namespace

bool source_pressed(const PadSample &s, std::string_view source) {
    using namespace pad_bits;
    const std::uint32_t b = s.buttons;
    if (source == "south") return (b & kCross) != 0;
    if (source == "east") return (b & kCircle) != 0;
    if (source == "west") return (b & kSquare) != 0;
    if (source == "north") return (b & kTriangle) != 0;
    if (source == "left_shoulder") return (b & kL1) != 0;
    if (source == "right_shoulder") return (b & kR1) != 0;
    if (source == "left_trigger") return (b & kL2) != 0 || s.left_trigger >= kTriggerPressed;
    if (source == "right_trigger") return (b & kR2) != 0 || s.right_trigger >= kTriggerPressed;
    if (source == "start") return (b & kOptions) != 0;
    if (source == "back") return touch_click(s, false);
    if (source == "guide") return touch_click(s, true);
    if (source == "left_stick") return (b & kL3) != 0;
    if (source == "right_stick") return (b & kR3) != 0;
    if (source == "dpad_up") return (b & kUp) != 0;
    if (source == "dpad_down") return (b & kDown) != 0;
    if (source == "dpad_left") return (b & kLeft) != 0;
    if (source == "dpad_right") return (b & kRight) != 0;
    return false;
}

std::vector<std::string_view> newly_pressed(const PadSample &before, const PadSample &now) {
    static constexpr std::string_view kSources[] = {
        "south", "east", "west", "north", "left_shoulder", "right_shoulder", "left_trigger", "right_trigger", "start",
        "back", "left_stick", "right_stick", "dpad_up", "dpad_down", "dpad_left", "dpad_right"};
    std::vector<std::string_view> out;
    for (std::string_view source : kSources) {
        if (source_pressed(now, source) && !source_pressed(before, source)) out.push_back(source);
    }
    return out;
}

bool binding_pressed(const PadSample &s, std::string_view binding) {
    while (!binding.empty()) {
        const std::size_t plus = binding.find('+');
        const std::string_view part = trim(binding.substr(0, plus));
        if (!part.empty() && source_pressed(s, part)) return true;
        if (plus == std::string_view::npos) break;
        binding.remove_prefix(plus + 1);
    }
    return false;
}

host::GamepadState map_pad(const PadSample &s, const host::PadBindings &p) {
    host::GamepadState g;
    if (!s.connected || (s.buttons & pad_bits::kIntercepted) != 0) return g;
    g.south = binding_pressed(s, p.south);
    g.east = binding_pressed(s, p.east);
    g.west = binding_pressed(s, p.west);
    g.north = binding_pressed(s, p.north);
    g.left_shoulder = binding_pressed(s, p.left_shoulder);
    g.right_shoulder = binding_pressed(s, p.right_shoulder);
    g.start = binding_pressed(s, p.start);
    g.select = binding_pressed(s, p.select);
    g.guide = source_pressed(s, "guide");
    g.up = binding_pressed(s, p.up);
    g.down = binding_pressed(s, p.down);
    g.left = binding_pressed(s, p.left);
    g.right = binding_pressed(s, p.right);
    if (p.stick == "left") {
        g.left_x = axis(s.left_x);
        g.left_y = axis(s.left_y);
    } else if (p.stick == "right") {
        g.left_x = axis(s.right_x);
        g.left_y = axis(s.right_y);
    }
    g.right_x = axis(s.right_x);
    g.right_y = axis(s.right_y);
    return g;
}

} // namespace mhf::ps5
