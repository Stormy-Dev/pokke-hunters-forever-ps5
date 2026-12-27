#pragma once

// Where each player's picture goes in the window in split screen: 1 player all of it, 2 one above the other (or side by
// side), 3 three quadrants (the fourth is left for a status panel), 4 the four quadrants. Rectangles in pixels, whole
// and without gaps: an odd size gives the right or bottom ones the extra pixel. No Vulkan here.

#include <algorithm>
#include <vector>

namespace mhf::psp {

struct ViewRect {
    int x = 0, y = 0, width = 0, height = 0;
    friend bool operator==(const ViewRect &, const ViewRect &) = default;
};

// The rectangles of `players` (clamped to 1..4) players in a window of width x height, in player order.
inline std::vector<ViewRect> split_layout(int players, int width, int height, bool side_by_side = false) {
    players = std::clamp(players, 1, 4);
    width = std::max(width, 0);
    height = std::max(height, 0);
    const int half_w = width / 2, half_h = height / 2;
    if (players == 1) return {{0, 0, width, height}};
    if (players == 2) {
        if (side_by_side) return {{0, 0, half_w, height}, {half_w, 0, width - half_w, height}};
        return {{0, 0, width, half_h}, {0, half_h, width, height - half_h}};
    }
    std::vector<ViewRect> quadrants = {{0, 0, half_w, half_h},
                                       {half_w, 0, width - half_w, half_h},
                                       {0, half_h, half_w, height - half_h},
                                       {half_w, half_h, width - half_w, height - half_h}};
    quadrants.resize(static_cast<std::size_t>(players));
    return quadrants;
}

// What is left over for the status panel: the fourth quadrant with 3 players, nothing otherwise.
inline ViewRect split_status_panel(int players, int width, int height) {
    if (players != 3) return {};
    const int half_w = std::max(width, 0) / 2, half_h = std::max(height, 0) / 2;
    return {half_w, half_h, std::max(width, 0) - half_w, std::max(height, 0) - half_h};
}

// `rect` without a border of `border` pixels on each side (never smaller than 1x1).
inline ViewRect inset(const ViewRect &rect, int border) {
    const int bx = std::clamp(border, 0, std::max((rect.width - 1) / 2, 0));
    const int by = std::clamp(border, 0, std::max((rect.height - 1) / 2, 0));
    return {rect.x + bx, rect.y + by, rect.width - 2 * bx, rect.height - 2 * by};
}

} // namespace mhf::psp
