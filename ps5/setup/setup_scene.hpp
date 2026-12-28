// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The setup screen's big pictures, made in code at the display's size: mountains at sundown, parchment, a wooden sign; and
// the game's map scaled to the display. Used by setup_draw.cpp only.

#include "setup_art.hpp"

#include "overlay/painter.hpp" // Color

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace mhf::ps5::setup_scene {

using overlay::Color;
using Pixels = std::vector<std::uint32_t>; // RGBA, R in the low byte

constexpr float kWidth = 1920.0f, kHeight = 1080.0f; // the picture everything is laid out on

struct Box {
    float x, y, w, h;
};

// Where that picture lies on the display: all of it to be seen; the background goes on around it.
struct Place {
    int width, height;
    float scale, left, top;
    Place(int w, int h)
        : width(w), height(h), scale(std::min(static_cast<float>(w) / kWidth, static_cast<float>(h) / kHeight)),
          left((static_cast<float>(w) - kWidth * scale) / 2.0f), top((static_cast<float>(h) - kHeight * scale) / 2.0f) {}
    [[nodiscard]] float x(int px) const { return (static_cast<float>(px) + 0.5f - left) / scale; }
    [[nodiscard]] float y(int py) const { return (static_cast<float>(py) + 0.5f - top) / scale; }
    [[nodiscard]] int px(float x) const { return static_cast<int>(std::lround(left + x * scale)); }
    [[nodiscard]] int py(float y) const { return static_cast<int>(std::lround(top + y * scale)); }
    [[nodiscard]] std::size_t at(int x, int y) const { return static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x); }
};

inline float mix(float a, float b, float t) { return a + (b - a) * t; }
inline Color mix(Color a, Color b, float t) { return {mix(a.r, b.r, t), mix(a.g, b.g, t), mix(a.b, b.b, t)}; }
float hash(int x, int y);      // 0..1
float noise(float x, float y); // 0..1, smooth

// The rows shared out to a few threads: the big pictures are made while the player waits.
template <class Row> void for_rows(int from, int to, Row row) {
    const int threads = std::min(4, static_cast<int>(std::max(1u, std::thread::hardware_concurrency())));
    const auto part = [&](int i) {
        for (int y = from + (to - from) * i / threads, end = from + (to - from) * (i + 1) / threads; y < end; ++y) row(y);
    };
    std::vector<std::thread> helpers;
    for (int i = 1; i < threads; ++i) helpers.emplace_back(part, i);
    part(0);
    for (std::thread &t : helpers) t.join();
}

// Mountains at sundown, like a woodcut: the sun with its rays, ridge before ridge, firs at the front.
void paint_mountains(Pixels &out, const Place &place);
// The game's map over the whole display (cropped, never bars), a little darker towards the edges.
void paint_map(Pixels &out, const Place &place, const SetupPicture &map);
// A sheet of parchment with a torn, darkened edge and its shadow.
void paint_parchment(Pixels &out, const Place &place, const Box &box);
// A wooden sign on two ropes from the top of the picture.
void paint_sign(Pixels &out, const Place &place, const Box &box);

} // namespace mhf::ps5::setup_scene
