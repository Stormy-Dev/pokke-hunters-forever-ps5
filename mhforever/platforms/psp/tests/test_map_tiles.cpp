// MapTiles: every texel something was drawn to lies in a rectangle, none of them twice, and none outside the map.
#include "frontend/map_tiles.hpp"

#include <cstdio>
#include <limits>
#include <random>

using mhf::psp::shadow::MapTiles;

static int failed = 0;
#define EXPECT(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); ++failed; } } while (0)

int main() {
    constexpr std::uint32_t size = 2048;
    std::vector<MapTiles::Rect> rects;
    MapTiles none;
    none.rectangles(size, rects);
    EXPECT(none.empty() && rects.empty());
    none.mark(1.5f, 0.0f, 2.0f, 0.1f, 0.01f); // beside the map
    EXPECT(none.empty());

    std::mt19937 random(7);
    std::uniform_real_distribution<float> place(-1.3f, 1.3f), side(0.0f, 0.4f);
    for (int round = 0; round < 300; ++round) {
        MapTiles tiles;
        std::vector<std::array<float, 4>> boxes(static_cast<std::size_t>(1 + round % 9));
        for (auto &b : boxes) {
            b = {place(random), place(random), 0.0f, 0.0f};
            b[2] = b[0] + side(random), b[3] = b[1] + side(random);
            tiles.mark(b[0], b[1], b[2], b[3], 2.0f / size);
        }
        tiles.rectangles(size, rects);
        std::vector<int> hit(MapTiles::kSide * MapTiles::kSide);
        for (const auto &r : rects) {
            EXPECT(r.width != 0 && r.height != 0 && r.x + r.width <= size && r.y + r.height <= size);
            for (std::uint32_t y = r.y / 64; y < (r.y + r.height) / 64; ++y)
                for (std::uint32_t x = r.x / 64; x < (r.x + r.width) / 64; ++x) ++hit[y * MapTiles::kSide + x];
        }
        for (const int h : hit) EXPECT(h <= 1);
        for (const auto &b : boxes) {
            for (int i = 0; i <= 8; ++i) {
                for (int j = 0; j <= 8; ++j) {
                    const float x = b[0] + (b[2] - b[0]) * static_cast<float>(i) / 8.0f, y = b[1] + (b[3] - b[1]) * static_cast<float>(j) / 8.0f;
                    if (x < -1.0f || y < -1.0f || x >= 1.0f || y >= 1.0f) continue;
                    const auto tx = static_cast<std::uint32_t>((x * 0.5f + 0.5f) * size) / 64, ty = static_cast<std::uint32_t>((y * 0.5f + 0.5f) * size) / 64;
                    EXPECT(hit[ty * MapTiles::kSide + tx] == 1);
                }
            }
        }
    }
    MapTiles all;
    all.mark(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f, 0.0f, 0.0f);
    all.rectangles(size, rects);
    EXPECT(rects.size() == 1 && rects[0].width == size && rects[0].height == size);
    std::printf(failed == 0 ? "map tiles ok\n" : "%d failed\n", failed);
    return failed == 0 ? 0 : 1;
}
