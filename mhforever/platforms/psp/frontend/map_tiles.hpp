#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mhf::psp::shadow {

// Which parts of a map of shadows were drawn over since the kept scenery was copied into it: only those are copied the next
// time. A grid of 32 x 32 tiles; the maps' sides are multiples of it.
class MapTiles {
public:
    static constexpr std::uint32_t kSide = 32;
    struct Rect {
        std::uint32_t x{}, y{}, width{}, height{};
    };
    void clear() { rows_.fill(0); }
    [[nodiscard]] bool empty() const {
        return std::all_of(rows_.begin(), rows_.end(), [](std::uint32_t r) { return r == 0; });
    }
    // What lies between these corners, each in the map's own -1..1; `margin` in the same measure. Nothing outside the map.
    void mark(float x0, float y0, float x1, float y1, float margin) {
        if (!(x0 <= x1) || !(y0 <= y1)) { // also what is not a number: anywhere
            if (std::isnan(x0) || std::isnan(y0) || std::isnan(x1) || std::isnan(y1)) rows_.fill(~0u);
            return;
        }
        if (x1 + margin < -1.0f || y1 + margin < -1.0f || x0 - margin > 1.0f || y0 - margin > 1.0f) return;
        const std::uint32_t left = tile(x0 - margin), right = tile(x1 + margin), top = tile(y0 - margin), bottom = tile(y1 + margin);
        const std::uint32_t bits = (~0u >> (kSide - 1u - (right - left))) << left;
        for (std::uint32_t y = top; y <= bottom; ++y) rows_[y] |= bits;
    }
    // The marked tiles as few rectangles, in texels of a map with sides of `size`: runs of tiles, rows alike as one.
    void rectangles(std::uint32_t size, std::vector<Rect> &out) const {
        out.clear();
        const std::uint32_t step = size / kSide;
        for (std::uint32_t y = 0; y < kSide;) {
            std::uint32_t end = y + 1;
            while (end < kSide && rows_[end] == rows_[y]) ++end;
            for (std::uint32_t x = 0; x < kSide;) {
                if ((rows_[y] >> x & 1u) == 0) {
                    ++x;
                    continue;
                }
                const std::uint32_t first = x;
                while (x < kSide && (rows_[y] >> x & 1u) != 0) ++x;
                out.push_back({first * step, y * step, (x - first) * step, (end - y) * step});
            }
            y = end;
        }
    }

    [[nodiscard]] const std::array<std::uint32_t, kSide> &rows() const { return rows_; }

private:
    static std::uint32_t tile(float at) {
        return static_cast<std::uint32_t>(std::clamp((at * 0.5f + 0.5f) * static_cast<float>(kSide), 0.0f, static_cast<float>(kSide - 1u)));
    }
    std::array<std::uint32_t, kSide> rows_{};
};

} // namespace mhf::psp::shadow
