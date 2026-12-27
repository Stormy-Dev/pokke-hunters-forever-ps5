// HUD size and widescreen for the game's 2D (frontend/hud_layout.hpp), as both renderers place it: the quest HUD shrinks
// into its corners, 2D over a widened 3D picture is narrowed toward its edge, the middle or a name tag's figure, and
// what covers the whole screen is left alone. Made-up draws at the places the game uses; no game data.

#include "hud_layout.hpp"

#include "check.hpp"

#include <cmath>
#include <span>
#include <vector>

using namespace mhf::psp;

namespace {

struct V {
    float x, y, u, v;
};

// A sprite as the renderers draw it: two triangles, the texture across all of it.
std::vector<V> sprite(float x1, float y1, float x2, float y2) {
    return {{x1, y1, 0, 0}, {x2, y1, 1, 0}, {x1, y2, 0, 1}, {x2, y1, 1, 0}, {x2, y2, 1, 1}, {x1, y2, 0, 1}};
}

bool near(float a, float b) { return std::fabs(a - b) < 1e-3f; }

constexpr std::uint32_t kScreen = 0x88000; // a shown framebuffer
constexpr std::uint32_t kLayer = 3;        // the clock's layer

HudLayout::Placement place(HudLayout &hud, std::vector<V> &v, std::uint32_t layer, int size, std::uint32_t target = kScreen) {
    HudLayout::Batch2d b;
    b.layer = layer;
    b.target = target;
    return hud.place_2d(std::span<V>(v), b, size);
}

void hud_size() {
    HudLayout hud;
    auto clock = sprite(8, 8, 60, 56);
    MHF_CHECK(!place(hud, clock, kLayer, 50).resized()); // not on a screen shown yet
    hud.shown(kScreen);
    MHF_CHECK(hud.is_shown(kScreen) && !hud.is_shown(kScreen + 0x1000));

    clock = sprite(8, 8, 60, 56);
    HudLayout::Placement p = place(hud, clock, kLayer, 50);
    MHF_CHECK(near(p.scale, 0.5f) && p.ax == 0.0f && p.ay == 0.0f && p.narrow == 1.0f);
    MHF_CHECK(near(clock[0].x, 4.0f) && near(clock[0].y, 4.0f) && near(clock[4].x, 30.0f) && near(clock[4].y, 28.0f));
    MHF_CHECK(near(p.x(60.0f), 30.0f) && near(p.y(56.0f), 28.0f)); // the scissor follows
    auto bar = sprite(64, 10, 400, 20); // the rest of the layer: wherever it reaches
    p = place(hud, bar, kLayer, 50);
    MHF_CHECK(near(p.scale, 0.5f) && p.ax == 0.0f);

    auto map = sprite(330, 40, 460, 170); // the next layer: the minimap, then the item panel
    p = place(hud, map, kLayer + 1, 50);
    MHF_CHECK(near(p.scale, 0.5f) && p.ax == 480.0f && p.ay == 0.0f);
    auto items = sprite(312, 210, 340, 240);
    p = place(hud, items, kLayer + 1, 50);
    MHF_CHECK(near(p.scale, 0.5f) && p.ax == 480.0f && p.ay == 272.0f);
    auto message = sprite(100, 200, 300, 230); // a later layer keeps its size
    MHF_CHECK(!place(hud, message, kLayer + 3, 50).resized());
    auto fade = sprite(0, 0, 480, 272); // the whole screen
    MHF_CHECK(!place(hud, fade, kLayer, 50).resized());
    auto full_size = sprite(8, 8, 60, 56);
    MHF_CHECK(!place(hud, full_size, kLayer, 100).resized());

    MHF_CHECK(hud.finish_flip(1)); // the quest HUD was drawn
    auto menu = sprite(100, 100, 200, 120);
    MHF_CHECK(!place(hud, menu, kLayer, 50).resized()); // no clock this flip: nothing is the HUD
    MHF_CHECK(!hud.finish_flip(2));
}

void texels() {
    HudLayout hud;
    hud.shown(kScreen);
    auto clock = sprite(8, 8, 60, 56);
    HudLayout::Batch2d b;
    b.layer = kLayer;
    b.target = kScreen;
    b.textured = true;
    b.tex_width = 64;
    b.tex_height = 64;
    const HudLayout::Placement p = hud.place_2d(std::span<V>(clock), b, 50);
    // Filtered once sized: pulled in by half a texel, and drawn clamped (no repeating pattern).
    MHF_CHECK(p.clamp);
    MHF_CHECK(near(clock[0].u, 0.5f / 64.0f) && near(clock[1].u, 1.0f - 0.5f / 64.0f) && near(clock[2].v, 1.0f - 0.5f / 64.0f));
}

void widescreen() {
    HudLayout hud;
    hud.shown(kScreen);
    hud.set_wide_aspect(2.0f);
    const float stretch = 2.0f / (480.0f / 272.0f);
    MHF_CHECK(near(hud.stretch(), stretch));
    // A screen without 3D (a menu) keeps the PSP's shape, and its 2D is left alone.
    auto text = sprite(200, 100, 280, 120);
    MHF_CHECK(!place(hud, text, 7, 100).resized());
    MHF_CHECK(near(hud.picture_aspect(true), 480.0f / 272.0f));
    hud.finish_flip(1);

    // 3D: the picture is stretched to the window, 2D drawn over it narrowed so it keeps its shape.
    const auto ground = sprite(-100, 0, 580, 272);
    MHF_CHECK(hud.note_3d(std::span<const V>(ground), false, false, false) == 1.0f);
    MHF_CHECK(hud.has_3d() && near(hud.picture_aspect(true), 2.0f) && near(hud.picture_aspect(false), 480.0f / 272.0f));
    text = sprite(200, 100, 280, 120);
    HudLayout::Placement p = place(hud, text, 7, 100);
    MHF_CHECK(near(p.narrow, 1.0f / stretch) && p.toward == 240.0f && p.scale == 1.0f);
    MHF_CHECK(near(text[0].x, 240.0f - 40.0f / stretch) && near(text[1].x, 240.0f + 40.0f / stretch) && text[0].y == 100.0f);
    // The quest HUD goes to the edge it sits at, after its own sizing.
    auto clock = sprite(8, 8, 60, 56);
    p = place(hud, clock, kLayer, 50);
    MHF_CHECK(p.toward == 0.0f && near(clock[4].x, 30.0f / stretch) && near(clock[4].y, 28.0f));
    auto map = sprite(330, 40, 460, 170);
    p = place(hud, map, kLayer + 1, 100);
    MHF_CHECK(p.toward == 480.0f && p.scale == 1.0f && near(map[4].x, 480.0f - 20.0f / stretch));
    // A fade over the whole screen stretches with the picture.
    auto fade = sprite(0, 0, 480, 272);
    MHF_CHECK(!place(hud, fade, 9, 100).resized());

    // A weather overlay as wide as the PSP's picture is widened with it; anything else is not.
    const auto sheet = sprite(0, -8, 480, 280);
    MHF_CHECK(near(hud.note_3d(std::span<const V>(sheet), false, true, false), stretch));
    MHF_CHECK(hud.note_3d(std::span<const V>(sheet), false, false, false) == 1.0f);
    auto widened = sheet;
    HudLayout::widen(std::span<V>(widened), stretch);
    MHF_CHECK(near(widened[0].x, 240.0f - 240.0f * stretch) && near(widened[4].x, 240.0f + 240.0f * stretch));

    // A name tag over a hunter's head keeps to the head: narrowed toward the figure under it, not the middle.
    const auto head = sprite(90, 120, 130, 200);
    hud.note_3d(std::span<const V>(head), false, false, true);
    auto letter = sprite(104, 104, 111, 118);
    p = place(hud, letter, 12, 100);
    MHF_CHECK(near(p.toward, 110.0f));
    auto next = sprite(112, 104, 119, 118); // the next letter of the same tag takes the same anchor
    p = place(hud, next, 12, 100);
    MHF_CHECK(near(p.toward, 110.0f));
    MHF_CHECK(hud.finish_flip(2)); // with the clock: a quest

    // Off again: nothing is narrowed and the picture keeps the PSP's shape.
    hud.set_wide_aspect(0.0f);
    hud.note_3d(std::span<const V>(ground), false, false, false);
    text = sprite(200, 100, 280, 120);
    MHF_CHECK(!place(hud, text, 7, 100).resized());
    MHF_CHECK(near(hud.picture_aspect(true), 480.0f / 272.0f));
}

} // namespace

int main() {
    hud_size();
    texels();
    widescreen();
    return mhf::test::finish("hud layout");
}
