// SPDX-License-Identifier: GPL-3.0-or-later
// The tile's icon (tile_icon.hpp) from made-up pictures: size, opaque, the background's colour at the top, the logo's
// at the bottom centre; no logo without a panel; nothing without a background. MHF_TILE_ICON_ISO / MHF_TILE_ICON_OUT:
// a real disc's icon, to look at.
#include "tile_icon.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {
int failures = 0;
#define EXPECT(x) ((x) ? void() : (void)(++failures, std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x)))

mhf::ps5::Rgba fill(int w, int h, std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) {
    mhf::ps5::Rgba p{w, h, std::vector<std::uint8_t>(static_cast<std::size_t>(w) * h * 4)};
    for (std::size_t i = 0; i < p.pixels.size(); i += 4) p.pixels[i] = r, p.pixels[i + 1] = g, p.pixels[i + 2] = b, p.pixels[i + 3] = a;
    return p;
}

const std::uint8_t *at(const mhf::ps5::Rgba &p, int x, int y) { return &p.pixels[(static_cast<std::size_t>(y) * p.width + x) * 4]; }
} // namespace

int main() {
    const mhf::ps5::Rgba background = fill(480, 272, 0, 200, 0, 255);
    mhf::ps5::Rgba panel = fill(310, 180, 40, 0, 60, 208); // the panel: a little transparent
    for (int y = 20; y < 70; ++y) {
        for (int x = 20; x < 130; ++x) {
            std::uint8_t *p = &panel.pixels[(static_cast<std::size_t>(y) * 310 + x) * 4];
            p[0] = 255, p[1] = 0, p[2] = 0, p[3] = 255; // the logo: red, opaque
        }
    }
    const auto icon = mhf::ps5::compose_tile_icon(background, panel);
    EXPECT(icon && icon->width == 512 && icon->height == 512 && icon->pixels.size() == 512u * 512u * 4u);
    if (icon) {
        EXPECT(at(*icon, 10, 2)[1] > 150 && at(*icon, 10, 2)[0] < 20); // green at the top, barely darker
        EXPECT(at(*icon, 256, 400)[0] > 200 && at(*icon, 256, 400)[1] < 30); // the logo, red, bottom centre
        EXPECT(at(*icon, 20, 500)[1] < 120); // darker at the bottom
        bool opaque = true;
        for (std::size_t i = 3; i < icon->pixels.size(); i += 4) opaque = opaque && icon->pixels[i] == 255;
        EXPECT(opaque);
    }
    const auto plain = mhf::ps5::compose_tile_icon(background, {});
    EXPECT(plain && at(*plain, 256, 400)[0] < 20); // no panel, no logo
    EXPECT(!mhf::ps5::compose_tile_icon({}, panel));

    if (const char *iso = std::getenv("MHF_TILE_ICON_ISO")) {
        std::string note;
        const char *out = std::getenv("MHF_TILE_ICON_OUT");
        const bool wrote = mhf::ps5::update_tile_icon(iso, out != nullptr ? out : "icon0.png", note);
        std::printf("tile icon: %s (%s)\n", wrote ? "written" : "not written", note.c_str());
    }
    std::printf("tile_icon: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
