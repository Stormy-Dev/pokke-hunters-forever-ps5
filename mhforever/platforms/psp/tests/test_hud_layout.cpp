// HUD size and widescreen for the game's 2D (frontend/hud_layout.hpp), as both renderers place it: the quest HUD shrinks
// into its corners, 2D over a widened 3D picture is narrowed toward its edge, the middle or a name tag's figure, and
// what covers the whole screen is left alone. Made-up draws at the places the game uses; no game data.

#include "hud_layout.hpp"

#include "check.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

using namespace mhf::psp;

namespace {

struct V {
    float x, y, u, v;
    float inv_w = 1.0f / 40.0f;
};

// A sprite as the renderers draw it: two triangles, the texture across all of it.
std::vector<V> sprite(float x1, float y1, float x2, float y2) {
    return {{x1, y1, 0, 0}, {x2, y1, 1, 0}, {x1, y2, 0, 1}, {x2, y1, 1, 0}, {x2, y2, 1, 1}, {x1, y2, 0, 1}};
}

// A haze as Freedom Unite hangs it on the camera in the forest and hills, in a picture `stretch` times as wide as the PSP's:
// 544 to either side at the bottom (y 355), 212 at the top (y -83), in a grid of 8x4.
std::vector<V> haze_sheet(float stretch) {
    const auto at = [&](int i, int j) {
        const float down = static_cast<float>(j) / 4.0f, half = (212.0f + 332.0f * down) / stretch;
        return V{240.0f + half * (static_cast<float>(i) / 4.0f - 1.0f), -83.0f + 438.0f * down, 0, 0};
    };
    std::vector<V> out;
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 8; ++i) {
            for (const V &v : {at(i, j), at(i + 1, j), at(i, j + 1), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1)}) out.push_back(v);
        }
    }
    return out;
}

// How far such a sheet reaches to either side at the picture's top edge.
float half_at_top(const std::vector<V> &sheet) {
    float top = 0.0f, bottom = 0.0f;
    for (const V &v : sheet) (v.y < 0.0f ? top : bottom) = std::max(v.y < 0.0f ? top : bottom, std::fabs(v.x - 240.0f));
    return top + (bottom - top) * 83.0f / 438.0f;
}

// A flat sheet before the camera from (x1, y1) to (x2, y2), in a grid of 4x4 (more than a small overlay's triangles).
std::vector<V> grid(float x1, float y1, float x2, float y2) {
    std::vector<V> out;
    const float w = 0.25f * (x2 - x1), h = 0.25f * (y2 - y1);
    for (int i = 0; i < 16; ++i) {
        const float x = x1 + w * static_cast<float>(i % 4), y = y1 + h * static_cast<float>(i / 4);
        for (const V &v : sprite(x, y, x + w, y + h)) out.push_back(v);
    }
    return out;
}

using Matrix = std::array<float, 12>;
constexpr std::array<float, 3> kEye{12000.0f, 800.0f, 17000.0f};

// A camera's right, up and back in the world.
std::array<std::array<float, 3>, 3> camera_axes(float yaw, float pitch) {
    const float c = std::cos(yaw), n = std::sin(yaw), p = std::cos(pitch), q = std::sin(pitch);
    return {{{c, 0, -n}, {n * q, p, c * q}, {n * p, -q, c * p}}};
}

// Its view matrix, from `eye`.
Matrix view_of(float yaw, float pitch, const std::array<float, 3> &eye = kEye) {
    const auto axes = camera_axes(yaw, pitch);
    Matrix view{};
    for (std::size_t row = 0; row < 3; ++row) {
        for (std::size_t k = 0; k < 3; ++k) {
            view[3 * k + row] = axes[row][k];
            view[9 + row] -= axes[row][k] * eye[k];
        }
    }
    return view;
}

// A model turned with that camera and scaled, `x`, `y`, `ahead` from the eye.
Matrix model_at(float yaw, float pitch, float scale, float x, float y, float ahead, const std::array<float, 3> &eye = kEye) {
    const auto axes = camera_axes(yaw, pitch);
    Matrix m{};
    for (std::size_t k = 0; k < 3; ++k) {
        for (std::size_t axis = 0; axis < 3; ++axis) m[3 * axis + k] = axes[axis][k] * scale;
        m[9 + k] = eye[k] + axes[0][k] * x + axes[1][k] * y - axes[2][k] * ahead;
    }
    return m;
}

// As the GE gets a matrix: floats without their lowest 8 bits.
Matrix ge_floats(Matrix m) {
    for (float &f : m) f = std::bit_cast<float>(std::bit_cast<std::uint32_t>(f) & 0xFFFFFF00u);
    return m;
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

    // So is a finer sheet hung on the camera, wider toward the bottom, whether or not it writes the depth; not without
    // widescreen. A beam in the scene is not: farther away, not flat to the camera, beside the middle or not over all of the height.
    const auto haze = haze_sheet(stretch);
    // Particles all over the picture, drawn as 3D sprites: without a depth (inv_w 1), so not a sheet.
    std::vector<V> particles;
    for (const auto &[x, y] : std::initializer_list<std::pair<float, float>>{{-6.0f, -6.0f}, {100.0f, 40.0f}, {470.0f, 100.0f}, {300.0f, 266.0f}, {50.0f, 200.0f}}) {
        for (V v : sprite(x, y, x + 12.0f, y + 12.0f)) {
            v.inv_w = 1.0f;
            particles.push_back(v);
        }
    }
    MHF_CHECK(particles.size() > 24u && hud.note_3d(std::span<const V>(particles), false, true, false, true) == 1.0f);
    const auto widened_by = [](HudLayout &h, const std::vector<V> &v, bool see_through = true, bool skinned = false) {
        return h.note_3d(std::span<const V>(v), false, false, skinned, see_through);
    };
    MHF_CHECK(haze.size() > 24 && near(widened_by(hud, haze), stretch));
    MHF_CHECK(widened_by(hud, haze, false) == 1.0f && widened_by(hud, haze, true, true) == 1.0f);
    auto beam = haze;
    for (V &v : beam) v.inv_w = 1.0f / 400.0f;
    MHF_CHECK(widened_by(hud, beam) == 1.0f);
    beam = haze;
    for (V &v : beam) v.inv_w = 1.0f / (40.0f + 0.01f * v.x);
    MHF_CHECK(widened_by(hud, beam) == 1.0f);
    beam = haze;
    for (V &v : beam) v.x += 300.0f;
    MHF_CHECK(widened_by(hud, beam) == 1.0f);
    beam = haze;
    for (V &v : beam) v.y = 136.0f + (v.y - 136.0f) * 0.5f;
    MHF_CHECK(widened_by(hud, beam) == 1.0f);
    // At every shape a window can have the widened sheet covers the picture's corners, as it does on the PSP.
    for (const float shape : {16.0f / 9.0f, 1.9f, 64.0f / 27.0f, 32.0f / 9.0f}) {
        HudLayout wide;
        wide.shown(kScreen);
        wide.set_wide_aspect(shape);
        auto sheet_here = haze_sheet(wide.stretch());
        for (std::size_t i = 0; i < sheet_here.size(); i += 3) { // a triangle all outside is left out before
            if (std::min({sheet_here[i].x, sheet_here[i + 1].x, sheet_here[i + 2].x}) <= 480.0f) continue;
            sheet_here.erase(sheet_here.begin() + static_cast<std::ptrdiff_t>(i), sheet_here.begin() + static_cast<std::ptrdiff_t>(i + 3));
            i -= 3;
        }
        const float by = widened_by(wide, sheet_here);
        MHF_CHECK(near(by, wide.stretch()));
        HudLayout::widen(std::span<V>(sheet_here), by);
        MHF_CHECK(half_at_top(sheet_here) >= 240.0f);
    }
    // Weather that hangs on the camera (the draw's matrices say so), at any depth and height: rain that slants away from the
    // camera and mist along the ground end at the PSP's edges, and are widened. What covers the wider picture as it is stays, and
    // so does the same sheet in the scene, a clear, or a hunter.
    HudLayout wide;
    wide.shown(kScreen);
    wide.set_wide_aspect(32.0f / 9.0f);
    const float twice = wide.stretch(), half = 240.0f / twice;
    const Matrix view = view_of(0.7f, 0.3f), weather = model_at(0.7f, 0.3f, 1.0f, 0, 0, 0);
    const auto begin = [&](HudLayout &h, const Matrix &world, bool same_state = false, std::uint32_t at = 0x1000) {
        int ended = 0;
        h.begin_draw({world, view, at, true, false, same_state}, 1.0f, [&] { ++ended; });
        return ended;
    };
    const auto hung_by = [&](const std::vector<V> &v, bool skinned = false, bool clear = false) {
        return wide.note_3d(std::span<const V>(v), clear, false, skinned, true);
    };
    const auto slanted = [](std::vector<V> v) {
        for (V &p : v) p.inv_w = 1.0f / (40.0f + 0.02f * p.y);
        return v;
    };
    const auto rain = slanted(grid(240.0f - 0.89f * half, -20.0f, 240.0f + 0.95f * half, 300.0f));
    const auto mist = slanted(grid(240.0f - 1.2f * half, 150.0f, 240.0f + 1.2f * half, 300.0f));
    const auto shell = slanted(grid(-100.0f, -20.0f, 580.0f, 300.0f));
    begin(wide, weather);
    MHF_CHECK(near(hung_by(rain), twice) && near(hung_by(mist), twice));
    MHF_CHECK(hung_by(rain, true) == 1.0f && hung_by(rain, false, true) == 1.0f);
    MHF_CHECK(hung_by(shell) == 1.0f && hung_by(slanted(grid(-100.0f, 150.0f, 580.0f, 300.0f))) == 1.0f);
    // Not a small piece in the middle, nor one that reaches the PSP's edge to one side only.
    MHF_CHECK(hung_by(sprite(230, 126, 250, 146)) == 1.0f && hung_by(slanted(grid(240.0f - 0.5f * half, -20, 240.0f + 0.5f * half, 300))) == 1.0f);
    MHF_CHECK(hung_by(slanted(grid(240.0f - 0.9f * half, -20, 240.0f + 1.6f * half, 300))) == 1.0f);
    // Particles, wherever they lie in a picture: never.
    for (int picture = 0; picture < 200; ++picture) {
        std::vector<V> all;
        for (int i = 0; i < 100; ++i) {
            const auto x = static_cast<float>((i * 83 + picture * 17 + i * i * 7) % 470), y = static_cast<float>((i * 57 + picture * 13) % 262);
            for (V v : sprite(x, y, x + 14.0f, y + 14.0f)) {
                v.inv_w = 1.0f;
                all.push_back(v);
            }
        }
        MHF_CHECK(hung_by(all) == 1.0f);
    }
    // Each sheet is looked at alone: a new draw ends the batch, and so does another part of the model with the same state; the
    // further strips of a part do not, nor do draws in the scene. Then the far layer is widened, whatever the near one covers.
    HudLayout layers;
    layers.shown(kScreen);
    layers.set_wide_aspect(32.0f / 9.0f);
    const Matrix scene{1, 0, 0, 0, 1, 0, 0, 0, 1, 500, 0, 900};
    std::vector<V> batch;
    std::vector<float> answers;
    const auto draw = [&](const std::vector<V> &v, const Matrix &world, bool same_state, std::uint32_t at) {
        layers.begin_draw({world, view, at, true, false, same_state}, 1.0f, [&] {
            if (!batch.empty()) answers.push_back(layers.note_3d(std::span<const V>(batch), false, false, false, true));
            batch.clear();
        });
        batch.insert(batch.end(), v.begin(), v.end());
    };
    draw(rain, scene, false, 0x100);
    draw(rain, scene, false, 0x200);
    MHF_CHECK(answers.empty());
    draw(shell, weather, false, 0x1000);
    draw(rain, weather, true, 0x2000);
    const std::vector<V> left_strip(rain.begin(), rain.begin() + 48), right_strip(rain.begin() + 48, rain.end());
    draw(left_strip, weather, false, 0x3000);
    draw(right_strip, weather, true, 0x3000);
    draw(rain, scene, false, 0x100);
    MHF_CHECK(answers.size() == 4 && answers[0] == 1.0f && answers[1] == 1.0f && near(answers[2], twice) && near(answers[3], twice));

    // The camera turns by 10 degrees a picture and moves: the weather keeps its width in every one of them, a sky never gets one.
    // (From picture 1: a camera exactly along the world's axes cannot tell the two apart, and takes both for a sky.)
    for (int picture = 1; picture < 200; ++picture) {
        const float yaw = 0.1745f * static_cast<float>(picture), pitch = 0.4f * std::sin(0.31f * static_cast<float>(picture));
        const std::array<float, 3> eye{9000.0f + 60.0f * static_cast<float>(picture), 800.0f, 17000.0f - 45.0f * static_cast<float>(picture)};
        const Matrix now = ge_floats(view_of(yaw, pitch, eye));
        const auto by = [&](const Matrix &world) {
            const Matrix sent = ge_floats(world);
            wide.begin_draw({sent, now, 0x1000, true, false, false}, 1.0f, [] {});
            return hung_by(rain);
        };
        MHF_CHECK(near(by(model_at(yaw, pitch, 60.0f, 0, 0, 0, eye)), twice) && near(by(model_at(yaw, pitch, 60.0f, 0, -12, 40, eye)), twice));
        MHF_CHECK(by(Matrix{1, 0, 0, 0, 1, 0, 0, 0, 1, eye[0], eye[1], eye[2]}) == 1.0f);
    }

    HudLayout psp;
    psp.shown(kScreen);
    MHF_CHECK(begin(psp, weather) == 0 && psp.note_3d(std::span<const V>(rain), false, false, false, true) == 1.0f);
    MHF_CHECK(widened_by(psp, haze_sheet(1.0f)) == 1.0f);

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

// A picture behind a menu or a loading screen (backdrops.hpp) in a view twice as wide as the PSP's screen: it fills the view in
// its own shape, and what lies over it is whole, at the same place with a model in the picture or without.
void wide_backdrop() {
    const float wide = 2.0f * 480.0f / 272.0f;
    HudLayout hud;
    hud.shown(kScreen);
    hud.set_wide_aspect(wide);
    const auto draw = [&](std::vector<V> v, std::uint32_t layer, Backdrop what = Backdrop::none, bool textured = true) {
        HudLayout::Batch2d b;
        b.layer = layer;
        b.target = kScreen;
        b.textured = textured;
        b.backdrop = what;
        const HudLayout::Placement p = hud.place_2d(std::span<V>(v), b, 100);
        MHF_CHECK(p.scale == 1.0f);
        return v;
    };
    const auto is = [](const std::vector<V> &v, float x1, float y1, float x2, float y2) {
        const HudLayout::Box b = HudLayout::box_of(std::span<const V>(v));
        return near(b.x1, x1) && near(b.y1, y1) && near(b.x2, x2) && near(b.y2, y2);
    };
    const auto whole = sprite(0, 0, 480, 272);

    // A menu: twice as high in PSP pixels is in shape in a picture shown twice as wide. Its heading stays whole, in the middle.
    for (const bool model : {false, true, false}) {
        MHF_CHECK(is(draw(whole, 2, Backdrop::picture), 0, -136, 480, 408));
        MHF_CHECK(near(hud.picture_aspect(true), wide) && near(hud.picture_aspect(false), 480.0f / 272.0f));
        if (model) hud.note_3d(std::span<const V>(sprite(200, 60, 280, 240)), false, false, true);
        MHF_CHECK(is(draw(sprite(48, 10, 432, 34), 3), 144, 10, 336, 34));
        MHF_CHECK(is(draw(sprite(8, 60, 158, 118), 9), 124, 60, 199, 118)); // a window on the left
        // The dotted line under it: as far as the view, its dots in shape.
        auto line = sprite(0, 40, 480, 48);
        for (V &v : line) v.u *= 30.0f;
        line = draw(line, 2);
        MHF_CHECK(is(line, 0, 40, 480, 48) && near(line[0].u, -15.0f) && near(line[1].u, 45.0f));
        MHF_CHECK(is(draw(whole, 17, Backdrop::none, false), 0, 0, 480, 272)); // the fade to black covers all of it
        hud.finish_flip(1);
    }

    // The map: what marks a place goes with it, "Now Loading" (from its own texture) and the line of text do not.
    const auto map = draw(whole, 2, Backdrop::map);
    const HudLayout::Box all = HudLayout::box_of(std::span<const V>(map));
    MHF_CHECK(near(all.y2 - all.y1, 544.0f) && all.y1 <= 0.0f && all.y2 >= 272.0f);
    const auto on_map = [&](float y) { return all.y1 + 2.0f * y; };
    MHF_CHECK(on_map(106.0f) >= 0.0f && on_map(226.0f) <= 272.0f); // the hunting grounds' shapes are all in the view
    MHF_CHECK(is(draw(sprite(164, 172, 224, 224), 9), 164, on_map(172), 224, on_map(224)));
    auto pieces = sprite(434, 232, 458, 256);
    for (const V &v : sprite(194, 240, 218, 264)) pieces.push_back(v);
    pieces = draw(pieces, 9, Backdrop::map);
    MHF_CHECK(is({pieces.begin(), pieces.begin() + 6}, 457, 232, 469, 256) && is({pieces.begin() + 6, pieces.end()}, 337, 240, 349, 264));
    MHF_CHECK(is(draw(sprite(180, 132, 188, 148), 9), 210, 132, 214, 148)); // a letter
    hud.finish_flip(2);

    // The flip in which a message comes: its paper and window over the map, placed as in the flips after it.
    for (const bool map_first : {true, false}) {
        if (map_first) {
            draw(whole, 2, Backdrop::map);
            draw(sprite(434, 232, 458, 256), 9, Backdrop::map);
        }
        MHF_CHECK(is(draw(whole, 9, Backdrop::picture), 0, -136, 480, 408));
        MHF_CHECK(is(draw(sprite(16, 84, 464, 188), 11), 128, 84, 352, 188));
        MHF_CHECK(is(draw(sprite(180, 132, 188, 148), 11), 210, 132, 214, 148));
        hud.finish_flip(2);
    }

    // A picture nobody named, and one that comes over something else: the PSP's shape, as before.
    MHF_CHECK(is(draw(whole, 2), 0, 0, 480, 272) && is(draw(sprite(48, 10, 432, 34), 3), 48, 10, 432, 34));
    MHF_CHECK(is(draw(whole, 9, Backdrop::picture), 0, 0, 480, 272));
    MHF_CHECK(near(hud.picture_aspect(true), 480.0f / 272.0f));
    hud.finish_flip(3);

    // The first picture without 3D after one with it: its 2D was narrowed before that was known, so it is shown wide too.
    hud.note_3d(std::span<const V>(sprite(0, 0, 480, 272)), false, false, false);
    hud.finish_flip(4);
    MHF_CHECK(is(draw(sprite(200, 100, 280, 120), 7), 220, 100, 260, 120) && near(hud.picture_aspect(true), wide));
    hud.finish_flip(5);
    MHF_CHECK(is(draw(sprite(200, 100, 280, 120), 7), 200, 100, 280, 120) && near(hud.picture_aspect(true), 480.0f / 272.0f));
    hud.finish_flip(6);

    // Where the scenery ends before the view does (the village at 21:9): the map fills the view all the same, a menu does not.
    hud.set_wide_aspect(21.0f / 9.0f, wide);
    MHF_CHECK(near(HudLayout::box_of(std::span<const V>(draw(whole, 2, Backdrop::map))).y1, all.y1) && near(hud.picture_aspect(true), wide));
    hud.finish_flip(7);
    hud.set_wide_aspect(21.0f / 9.0f, wide);
    draw(whole, 2, Backdrop::picture);
    MHF_CHECK(near(hud.picture_aspect(true), 21.0f / 9.0f));
    hud.finish_flip(8);

    // A view of the PSP's shape, or a hair wider (one, three or four players on a 16:9 screen): nothing moves.
    for (const float shape : {0.0f, 480.0f / 272.0f, 16.0f / 9.0f}) {
        hud.set_wide_aspect(shape);
        MHF_CHECK(is(draw(whole, 2, Backdrop::map), 0, 0, 480, 272) && is(draw(sprite(48, 10, 432, 34), 3), 48, 10, 432, 34));
        hud.finish_flip(7);
    }
}

// One black flip after a picture (cut_to_black): only when nothing but black was drawn, and not at the end of a fade.
void black_flip() {
    HudLayout hud;
    hud.shown(kScreen);
    std::uint64_t frame = 0;
    const auto draw = [&](bool clear, std::uint32_t colour, bool textured = false, std::uint32_t target = kScreen, bool colours = true) {
        auto v = sprite(0, 0, 480, 272);
        HudLayout::Batch2d b;
        b.layer = 2;
        b.target = target;
        b.textured = textured;
        b.clear = clear;
        b.clears_colour = clear && colours;
        b.colour = colour;
        (void)hud.place_2d(std::span<V>(v), b, 100);
    };
    const auto flip = [&] {
        const bool cut = hud.cut_to_black();
        hud.finish_flip(++frame);
        return cut;
    };
    const auto picture = [&] {
        draw(true, 0xFF000000u);
        draw(false, 0xFFFFFFFFu, true);
    };
    draw(true, 0xFF000000u);
    MHF_CHECK(!flip()); // black at the start: there was no picture
    picture();
    MHF_CHECK(!flip());
    draw(true, 0xFF000000u);
    MHF_CHECK(flip()); // black out of nowhere
    draw(true, 0xFF000000u);
    MHF_CHECK(!flip()); // and black still: shown black, one flip on
    picture();
    MHF_CHECK(!flip());
    MHF_CHECK(!flip()); // nothing drawn at all: not black, whatever is there
    // Faded out over several flips: black at once when the game says so. A fade not begun yet (seen through) is none.
    for (const std::uint32_t dark : {0x40000000u, 0x80000000u, 0xE0000000u}) {
        picture();
        draw(false, dark);
        MHF_CHECK(!flip());
    }
    draw(true, 0xFF000000u);
    MHF_CHECK(!flip());
    picture();
    draw(false, 0x00000000u);
    MHF_CHECK(!flip());
    draw(true, 0xFF000000u);
    MHF_CHECK(flip());
    // Another colour, 3D or 2D over it, a clear of the depth alone, another target: no black flip.
    picture();
    (void)flip();
    draw(true, 0xFFFFFFFFu);
    MHF_CHECK(!flip());
    picture();
    (void)flip();
    draw(true, 0xFF000000u);
    hud.note_3d(std::span<const V>(sprite(200, 60, 280, 240)), false, false, true);
    MHF_CHECK(!flip());
    draw(true, 0xFF000000u, false, kScreen, false);
    MHF_CHECK(!flip());
    picture();
    (void)flip();
    draw(true, 0xFF000000u, false, 0x110000);
    MHF_CHECK(!flip());
}

// ---- the display's setting (HudLayout::set_display)

// What a flip's pieces are, in the order the game draws them, and which of the four steps show them.
struct Piece {
    std::uint32_t layer;
    std::array<float, 4> box;
    const char *shown; // a letter a step: A all, n no names, N names only, o off
    bool textured = true;
};

bool drawn(const std::vector<V> &v) {
    const HudLayout::Box b = HudLayout::box_of(std::span<const V>(v));
    return b.x2 - b.x1 > 0.0f && b.y2 - b.y1 > 0.0f;
}

// The flip's pieces at every step, at the HUD's full size and at half of it in a wide picture; twice, as a layer is also known from
// the flip before.
void check_steps(const std::vector<Piece> &pieces, bool world = true) {
    constexpr std::array<char, 4> kLetters{'A', 'n', 'N', 'o'};
    for (std::size_t step = 0; step < kLetters.size(); ++step) {
        for (const bool wide : {false, true}) {
            HudLayout hud, plain;
            for (HudLayout *h : {&hud, &plain}) {
                h->shown(kScreen);
                h->set_wide_aspect(wide ? 2.4f : 0.0f);
            }
            hud.set_display(static_cast<ScreenDisplay>(step));
            for (std::uint64_t flip = 0; flip < 2; ++flip) {
                if (world) {
                    const auto tree = grid(100, 20, 300, 250);
                    for (HudLayout *h : {&hud, &plain}) h->note_3d(std::span<const V>(tree), false, false, false);
                }
                for (const Piece &piece : pieces) {
                    HudLayout::Batch2d b;
                    b.layer = piece.layer;
                    b.target = kScreen;
                    b.textured = piece.textured;
                    auto v = sprite(piece.box[0], piece.box[1], piece.box[2], piece.box[3]), as_ever = v;
                    const auto p = hud.place_2d(std::span<V>(v), b, wide ? 50 : 100);
                    plain.place_2d(std::span<V>(as_ever), b, wide ? 50 : 100);
                    const bool wanted = std::string_view(piece.shown).find(kLetters[step]) != std::string_view::npos;
                    if (drawn(v) != wanted || p.hidden == wanted) {
                        std::fprintf(stderr, "step %zu, layer %u, piece at %.0f,%.0f\n", step, piece.layer, piece.box[0], piece.box[1]);
                    }
                    MHF_CHECK(drawn(v) == wanted && p.hidden == !wanted);
                    // What stays is where it always is.
                    for (std::size_t i = 0; wanted && i < v.size(); ++i) MHF_CHECK(v[i].x == as_ever[i].x && v[i].y == as_ever[i].y);
                }
                hud.finish_flip(flip);
                plain.finish_flip(flip);
            }
        }
    }
}

void screen_display() {
    // A quest (as drawn, 2026-12-29): the clock, a bar, the hunter's plate, a comrade's with its health, an effect's sign beside
    // it, their letters, a name over a head; the minimap and the item panel; then a message's window, two layers on.
    check_steps({{8, {0, 0, 480, 272}, "AnNo", false}, // the fade
                 {9, {8, 8, 60, 56}, "An"}, {9, {56, 12, 320, 20}, "An"}, {9, {60, 29, 104, 41}, "An"},
                 {9, {8, 56, 24, 72}, "An"}, {9, {24, 56, 96, 72}, "An"}, {9, {96, 56, 104, 72}, "An"}, {9, {10, 56, 22, 72}, "An"},
                 {9, {8, 76, 24, 92}, "An"}, {9, {24, 76, 96, 92}, "An"}, {9, {26, 90, 98, 92}, "An", false}, {9, {104, 76, 116, 92}, "An"},
                 {9, {26, 58, 34, 72}, "An"}, {9, {34, 78, 42, 92}, "An"}, {9, {300, 100, 308, 114}, "AN"}, {9, {308, 100, 316, 114}, "AN"},
                 {10, {416, 135, 456, 175}, "An"}, {10, {312, 208, 328, 216}, "An"}, {10, {330, 240, 454, 260}, "An"},
                 {14, {160, 120, 176, 128}, "AnNo"}, {14, {176, 128, 304, 144}, "AnNo"}, {14, {174, 129, 181, 143}, "AnNo"}});
    // The start menu in a quest takes the item panel's layer, and its text the next.
    check_steps({{9, {8, 8, 60, 56}, "An"}, {10, {344, 40, 360, 48}, "AnNo"}, {10, {360, 48, 456, 176}, "AnNo"}, {10, {352, 65, 359, 79}, "AnNo"},
                 {11, {16, 84, 32, 92}, "AnNo"}, {11, {352, 100, 359, 114}, "AnNo"}});
    // The sight before the clock: known from the flip before, so not in the first one (checked apart, below).
    // The online hall: the tags, icons first; a sign over a head; the list of who is there, its names in the lower window.
    check_steps({{8, {0, 0, 480, 272}, "AnNo", false}, {9, {210, 120, 222, 136}, "AN"}, {9, {309, 85, 321, 101}, "AN"}, {9, {232, 106, 248, 122}, "An"},
                 {9, {225, 123, 233, 137}, "AN"}, {9, {224, 122, 232, 136}, "AN"},
                 {11, {368, 0, 384, 8}, "An"}, {11, {384, 8, 456, 24}, "An"}, {11, {376, 8, 396, 24}, "An"}, {11, {368, 32, 384, 40}, "An"},
                 {11, {376, 56, 464, 57}, "An", false}, {11, {400, 10, 407, 24}, "An"}, {11, {376, 42, 384, 56}, "An"},
                 {11, {8, 88, 24, 96}, "AnNo"}, {11, {24, 96, 168, 256}, "AnNo"}, {11, {376, 42, 384, 56}, "AnNo"}}); // and then a dialog
    // The village: what the buttons do at a door, then a dialog in the same layer.
    check_steps({{9, {210, 131, 222, 147}, "AN"}, {9, {225, 134, 233, 148}, "AN"},
                 {10, {218, 16, 250, 32}, "An"}, {10, {0, 16, 218, 32}, "An", false}, {10, {16, 16, 32, 32}, "An"}, {10, {190, 32, 222, 48}, "An"},
                 {10, {0, 32, 190, 48}, "An", false}, {10, {36, 34, 43, 48}, "An"},
                 {10, {216, 200, 232, 208}, "AnNo"}, {10, {232, 208, 456, 256}, "AnNo"}, {10, {224, 209, 231, 223}, "AnNo"}});
    // A dialog alone, its letters the size of a tag's; and a menu without the 3D world, whatever it looks like.
    check_steps({{9, {16, 84, 32, 92}, "AnNo"}, {9, {32, 92, 448, 180}, "AnNo"}, {9, {121, 96, 129, 110}, "AnNo"}});
    check_steps({{9, {210, 131, 222, 147}, "AnNo"}, {9, {225, 134, 233, 148}, "AnNo"}, {11, {368, 0, 384, 8}, "AnNo"}}, false);

    // Several pieces in one batch: each by itself. And the sight of a bowgun, before the clock, from the second flip on.
    HudLayout hud;
    hud.shown(kScreen);
    hud.set_display(ScreenDisplay::no_names);
    auto both = sprite(8, 8, 60, 56);
    for (const V &v : sprite(300, 100, 308, 114)) both.push_back(v);
    MHF_CHECK(!place(hud, both, kLayer, 100).hidden && both[4].x == 60.0f && both[6].x == both[10].x);
    hud.finish_flip(0);
    hud.set_display(ScreenDisplay::off);
    auto sight = sprite(230, 126, 250, 146);
    MHF_CHECK(place(hud, sight, kLayer, 100).hidden);
    auto clock = sprite(8, 8, 60, 56);
    MHF_CHECK(place(hud, clock, kLayer, 100).hidden);
    MHF_CHECK(hud.finish_flip(1)); // the quest HUD is known all the same

    MHF_CHECK(parse_screen_display("no-names") == ScreenDisplay::no_names && !parse_screen_display("none"));
    MHF_CHECK(kept_screen_display(ScreenDisplay::off) == ScreenDisplay::all && kept_screen_display(ScreenDisplay::names_only) == ScreenDisplay::all);
    MHF_CHECK(kept_screen_display(ScreenDisplay::no_names) == ScreenDisplay::no_names);
}

} // namespace

// Which draws hang on the camera, from their matrices.
void hung() {
    const Matrix view = view_of(0.7f, 0.3f);
    const auto model = [](float scale, float x, float y, float ahead) { return model_at(0.7f, 0.3f, scale, x, y, ahead); };
    MHF_CHECK(HudLayout::hung_on_camera(model(1.0f, 0, 0, 0), view));
    MHF_CHECK(HudLayout::hung_on_camera(model(75.0f, 0, 0, 40), view) && HudLayout::hung_on_camera(model(60.0f, 0, -12, 40), view));
    MHF_CHECK(!HudLayout::hung_on_camera(model(1.0f, 0, 0, 300), view)); // a sprite in the scene that faces the camera
    MHF_CHECK(!HudLayout::hung_on_camera(model(1.0f, 30, 0, 40), view));
    MHF_CHECK(!HudLayout::hung_on_camera(model(1.0f, 0, 0, 40), view, 1000.0f)); // where a unit is ten metres
    // A sky around the camera, but not turned with it: not even while the camera looks along its axes.
    const Matrix sky{1, 0, 0, 0, 1, 0, 0, 0, 1, kEye[0], kEye[1], kEye[2]};
    MHF_CHECK(!HudLayout::hung_on_camera(sky, view) && !HudLayout::hung_on_camera(sky, view_of(0, 0)) && !HudLayout::hung_on_camera(sky, view_of(0.005f, 0)));
    const Matrix none{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}; // vertices that are the camera's own already tell nothing
    MHF_CHECK(!HudLayout::hung_on_camera(none, none) && !HudLayout::hung_on_camera(none, view));
}

int main() {
    hung();
    hud_size();
    texels();
    widescreen();
    wide_backdrop();
    black_flip();
    screen_display();
    return mhf::test::finish("hud layout");
}
