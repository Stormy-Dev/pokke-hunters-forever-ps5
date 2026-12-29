#pragma once

// HUD size and widescreen for the game's 2D (LiveSettings::hud_size and wide_aspect), the same for every renderer
// (gl_backend.cpp, vk_backend.cpp): where each 2D batch on a shown screen goes, which 3D overlay is widened with a wider
// picture, and the shape the picture is shown at. The renderers hand over each batch's vertices (screen positions in
// PSP pixels, through-mode texture coordinates 0..1 across the texture) and draw what comes back; the scissor of a
// placed batch follows it (Placement::x, y). Pure: no SDL and no GPU, so the tests use it as it is.
//
// Screens without 3D keep the PSP's shape, but for those on a picture the game named (backdrops.hpp): it fills the wider
// view, in shape, and what is drawn over it is placed as over 3D. The same with a model before it, so nothing jumps.
//
// MHF_HUD_LOG=1 describes the 2D draws of every 300th flip (MHF_HUD_LOG_EVERY=<n>: of every n-th).

#include "backdrops.hpp"
#include "screen_display.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <set>
#include <optional>
#include <span>
#include <vector>

namespace mhf::psp {

class HudLayout {
public:
    struct Box {
        float x1{1e9f}, y1{1e9f}, x2{-1e9f}, y2{-1e9f};
        void add(float x, float y) {
            x1 = std::min(x1, x);
            y1 = std::min(y1, y);
            x2 = std::max(x2, x);
            y2 = std::max(y2, y);
        }
    };
    template <typename Vertex> static Box box_of(std::span<const Vertex> vertices) {
        Box box;
        for (const Vertex &v : vertices) box.add(v.x, v.y);
        return box;
    }

    // Where a 2D batch goes: scaled by `scale` toward (ax, ay) (the HUD size), then narrowed by `narrow` toward
    // x = `toward` (widescreen: 1 / the stretch, toward the left edge, the middle, the right edge or a name tag's own
    // middle), so that it keeps its shape once the picture is stretched to the window.
    struct Placement {
        float scale{1}, ax{0}, ay{0};
        float narrow{1}, toward{240};
        // Holds several pieces, each toward a point of its own (Portable 3rd's names over hunters in one draw, its HUD's text
        // of both sides), or a name over a hunter: the scissor stays as the game set it.
        bool keep_scissor{};
        bool names{}, text{}; // which of the first two (place_2d)
        bool clamp{}; // its texture coordinates stay inside the texture (no repeating pattern): sampled clamped
        bool moved{}; // on a backdrop: its vertices were placed one by one, the scissor stays as the game set it
        bool hidden{}; // nothing of it is drawn (set_display)
        [[nodiscard]] bool resized() const { return scale != 1.0f || narrow != 1.0f || moved; }
        [[nodiscard]] float x(float p) const { return toward + (ax + (p - ax) * scale - toward) * narrow; }
        [[nodiscard]] float y(float p) const { return ay + (p - ay) * scale; }
    };

    // A 2D batch: what decides where it goes, and what the log tells about it.
    struct Batch2d {
        std::uint32_t layer{0xFFFFu}; // the game's layer its draws are in (gpu::DrawInfo::layer)
        std::uint32_t target{};       // the framebuffer it draws into (its offset in VRAM)
        bool clear{};                 // clear mode
        bool self_sampled{};          // it reads a copy of its own target
        bool textured{};
        float tex_width{1}, tex_height{1};
        Backdrop backdrop{}; // what its texture is
        std::uint32_t colour{0xFFFFFFFFu}; // its first vertex's, red lowest
        bool clears_colour{};              // a clear that writes the colours, not the depth alone
        std::uint32_t scissor1{}, scissor2{}, blend{}; // GE registers, for the log only
    };

    HudLayout();

    // Widescreen: the shape the game's 3D is drawn at (LiveSettings::wide_aspect, 0: off), taken for the next flip.
    // `view`: the shape of the whole view, where a place's scenery ends before it (LiveSettings::view_aspect). A loading
    // screen's map has no such end.
    void set_wide_aspect(float aspect, float view = 0.0f) {
        frame_stretch_ = aspect > kPspAspect ? aspect / kPspAspect : 1.0f;
        map_stretch_ = std::max(frame_stretch_, aspect > 0.0f ? view / kPspAspect : 1.0f);
    }
    // How much of the game's display is drawn (LiveSettings::screen_display), taken for the next flip.
    void set_display(ScreenDisplay display) { display_ = display; }
    [[nodiscard]] ScreenDisplay display() const { return display_; }
    // This flip's stretch: the window's shape over the PSP's 480:272 (1: none).
    [[nodiscard]] float stretch() const { return frame_stretch_; }
    // A screen the game shows (present): the HUD is sized on those (two or three, in turn).
    void shown(std::uint32_t target);
    [[nodiscard]] bool is_shown(std::uint32_t target) const {
        return std::find(shown_.begin(), shown_.end(), target) != shown_.end();
    }
    // Whether a layer is the one with the quest HUD's clock, this flip (the sharpness gauge is in it).
    [[nodiscard]] bool in_quest_hud(std::uint32_t layer) const { return hud_layer_ != kNoLayer && layer == hud_layer_; }
    // The same for Portable 3rd, whose gauge comes before the clock: the clock's layer of the last flip.
    [[nodiscard]] bool in_third_quest_hud(std::uint32_t layer) const {
        return hud_layer_ == kNoLayer && last_third_hud_layer_ != kNoLayer && layer == last_third_hud_layer_;
    }
    [[nodiscard]] bool logging() const { return log_; }
    // Whether this flip is black out of nowhere: the game only cleared the shown screen to black, after a flip that showed
    // something and was not being faded out (Freedom Unite, for one flip before a loading screen).
    [[nodiscard]] bool cut_to_black() const { return blacked_ && !lit_ && last_lit_; }
    // Whether 3D was drawn on a shown screen this flip.
    [[nodiscard]] bool has_3d() const { return frame_has_3d_; }
    // The shape the picture of this flip is shown at: stretched when the game drew it with 3D in it or on a backdrop, the
    // PSP's 480:272 otherwise (a title, movies, and pictures the CPU made). Also stretched when 2D was narrowed for 3D that
    // then did not come (the first flip after it): shown at the PSP's shape, that 2D would be too thin for one picture.
    [[nodiscard]] float picture_aspect(bool drawn) const {
        return drawn && (frame_has_3d_ || narrowed_ || backdrop_ != Backdrop::none) ? kPspAspect * frame_stretch_ : kPspAspect;
    }
    // Ends the flip `frame` (the next flip's 2D starts again). Returns whether it drew the quest HUD (its clock), for
    // LiveSettings::quest_hud.
    bool finish_flip(std::uint64_t frame);

    // Places a 2D batch (see hud_layout.cpp), and moves its vertices there. `hud_size`: LiveSettings::hud_size. What the
    // display's setting leaves out (set_display) is drawn as nothing: its pieces shrink to a point. The batch stays a batch, so
    // what goes by the 2D's order (shadows and SMAA before it, the in-between pictures' pairs) is the same at every step.
    template <typename Vertex> Placement place_2d(std::span<Vertex> vertices, const Batch2d &batch, int hud_size) {
        if (display_ == ScreenDisplay::all) return place_shown(vertices, batch, hud_size);
        pieces_.clear(); // where the game put them
        const std::size_t piece = vertices.size() % 6u == 0 ? 6u : std::max<std::size_t>(vertices.size(), 1u);
        for (std::size_t i = 0; i < vertices.size(); i += piece) pieces_.push_back(box_of(std::span<const Vertex>(vertices.subspan(i, piece))));
        placed_as_ = nullptr;
        Placement p = place_shown(vertices, batch, hud_size);
        if (placed_as_ == nullptr) return p; // not on a shown screen, a fade, a backdrop
        std::size_t left_out = 0;
        for (std::size_t k = 0; k < pieces_.size(); ++k) {
            if (!leaves_out(pieces_[k], batch)) continue;
            ++left_out;
            for (Vertex &v : vertices.subspan(k * piece, piece)) v.x = v.y = 0.0f;
        }
        p.hidden = left_out != 0 && left_out == pieces_.size();
        return p;
    }

private:
    template <typename Vertex> Placement place_shown(std::span<Vertex> vertices, const Batch2d &batch, int hud_size) {
        const Box box = box_of(std::span<const Vertex>(vertices));
        note_dark(box, batch);
        if (Placement p; on_backdrop(vertices, box, batch, p)) {
            if (log_flip_) log_draw(box, batch, vertices.size(), "backdrop: ", backdrop_ == Backdrop::map ? "map" : "picture");
            return p;
        }
        const bool names = hud_layer_ == kNoLayer && batch.textured && last_third_hud_layer_ != kNoLayer &&
                           batch.layer + 1u == last_third_hud_layer_ &&
                           each_quest_name(std::span<const Vertex>(vertices), [](std::size_t, std::size_t, float, float) {});
        Placement p = place(box, batch, hud_size, vertices.size(), names);
        if (!p.resized()) return p;
        if (p.names) { // each toward its own middle, here; the loop below then leaves their x alone
            each_quest_name(std::span<const Vertex>(vertices), [&](std::size_t start, std::size_t count, float x1, float x2) {
                const float middle = 0.5f * (x1 + x2);
                for (std::size_t i = start; i < start + count; ++i) vertices[i].x = middle + (vertices[i].x - middle) * p.narrow;
            });
        }
        bool inside = true; // texture coordinates (through mode: 0..1 across the texture)
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            Vertex &v = vertices[i];
            if (p.text && i % 6u == 0) { // the item panel's to its corner, the name plates' to theirs
                const bool items = v.x >= 240.0f && v.y >= kThirdHudTop;
                p.ax = p.toward = items ? 480.0f : 0.0f;
                p.ay = items ? 272.0f : 0.0f;
            }
            if (!p.names) v.x = p.x(v.x);
            v.y = p.y(v.y);
            inside = inside && v.u >= -1e-3f && v.u <= 1.001f && v.v >= -1e-3f && v.v <= 1.001f;
        }
        if (batch.textured) inset_texels(vertices, batch);
        p.clamp = inside;
        return p;
    }

public:

    // A 3D batch drawn on a shown screen. Returns how much it is to be widened around x 240 when drawn (1: not at
    // all): a weather overlay sized to the PSP's picture (a snowstorm's darkening in front of the camera) still covers
    // the wider one. `overlay`: textured, blended and not writing the depth, as such an overlay is drawn; `skinned`: a
    // skinned draw (hunters, Felynes, monsters), whose box tells where a name tag sits; `see_through`: textured and blended,
    // whether or not it writes the depth. Whether it hangs on the camera is known from begin_draw.
    template <typename Vertex>
    float note_3d(std::span<const Vertex> vertices, bool clear, bool overlay, bool skinned, bool see_through = false) {
        if (log_flip_ && drawn_ != 0) ++after_3d_;
        if (!clear) frame_has_3d_ = lit_ = true; // widescreen: this flip shows 3D
        float widen = 1.0f;
        if (frame_stretch_ > 1.0f && vertices.size() <= 24 && overlay) {
            // A weather overlay: a few textured, blended triangles in front of the camera, not writing the depth, from
            // above the screen's top to below its bottom and around its middle, as wide as the PSP's picture or a
            // little more. In a wider picture its sides showed as bands; it is widened with the picture.
            const Box b = box_of(vertices);
            const float middle = 0.5f * (b.x1 + b.x2), width = b.x2 - b.x1;
            if (b.y1 <= 4.0f && b.y2 >= 268.0f && std::fabs(middle - 240.0f) <= 40.0f &&
                width >= 480.0f / frame_stretch_ * 0.9f && width <= 640.0f) {
                widen = frame_stretch_;
            }
        }
        if (frame_stretch_ > 1.0f && widen == 1.0f && see_through && !skinned &&
            (camera_sheet(vertices) || (hung_ && !clear && ends_beside(vertices)))) {
            widen = frame_stretch_;
        }
        // (A busy village draws more than a thousand skinned pieces a flip: the hunter's head must not fall past the end.)
        if (frame_stretch_ > 1.0f && skinned && figure_draws_.size() < 8192) {
            const Box b = box_of(vertices);
            const bool on_screen = b.x2 >= 0.0f && b.x1 <= 480.0f && b.y2 >= 0.0f && b.y1 <= 272.0f;
            if (on_screen && b.y2 - b.y1 >= 4.0f && b.x2 - b.x1 <= 160.0f) figure_draws_.push_back({b.x1, b.y1, b.x2, b.y2});
        }
        return widen;
    }
    // Widens the vertices of such an overlay (note_3d's answer) around x 240.
    template <typename Vertex> static void widen(std::span<Vertex> vertices, float by) {
        if (by == 1.0f) return;
        for (Vertex &v : vertices) v.x = 240.0f + (v.x - 240.0f) * by;
    }

    // A draw as the renderers get it (gpu::DrawInfo): its GE matrices (4x3), where its vertices are, whether they are
    // indexed, 2D, and whether nothing but where it reads changed since the draw before.
    struct Draw3d {
        const std::array<float, 12> &world, &view;
        std::uint32_t vertices{};
        bool indexed{}, through{}, same_state{};
    };
    // Before each draw. Calls end_batch() when the batch so far has to end first: a sheet that hangs on the camera is a batch
    // of its own, so that note_3d looks at it alone. (A model's part keeps one address for its indexed vertices, however many
    // draws it takes.) `world_scale`: LiveSettings::world_scale.
    template <typename EndBatch> void begin_draw(const Draw3d &draw, float world_scale, EndBatch end_batch) {
        bool hung = hung_, another = hung_ && draw.indexed && draw.vertices != hung_vertices_;
        if (!draw.same_state) {
            hung = frame_stretch_ > 1.0f && !draw.through && hung_on_camera(draw.world, draw.view, world_scale);
            another = hung;
        }
        if (another || hung != hung_) end_batch();
        hung_ = hung;
        hung_vertices_ = draw.vertices;
    }
    // Whether a 3D draw hangs on the camera: its model turns with the camera and sits at the eye or right in front of it, as
    // Freedom Unite places its weather (rain, sandstorm, blizzard, ground mist). The model may be scaled; a sprite that only
    // faces the camera sits farther away. A model that is not turned at all is a sky, whichever way the camera looks (the
    // game's camera, a little below what it looks at, is never exactly along the world's axes). The game
    // places the weather after it has moved the camera, with the inverse of the very view it draws the picture with, so
    // the two agree however fast the camera turns, but for the GE's 24-bit floats.
    [[nodiscard]] static bool hung_on_camera(const std::array<float, 12> &world, const std::array<float, 12> &view, float world_scale = 1.0f);

    static constexpr float kPspAspect = 480.0f / 272.0f;

private:
    // Whether a sheet that hangs on the camera is made for the PSP's picture and ends beside the wider one's edges: it reaches
    // about as far as the PSP's picture (Freedom Unite's narrowest rain 0.89 of it) to both sides alike, and at some height covers
    // the middle but not both edges. Not particles (3D sprites and points, inv_w 1), wherever they happen to lie. One that
    // covers the wider picture as it is stays.
    template <typename Vertex> [[nodiscard]] bool ends_beside(std::span<const Vertex> vertices) const {
        if (vertices.empty()) return false;
        for (const Vertex &v : vertices) {
            if (!(v.inv_w < 1.0f)) return false;
        }
        const Box box = box_of(vertices);
        const float left = std::min(240.0f - box.x1, 240.0f), right = std::min(box.x2 - 240.0f, 240.0f);
        if (std::min(left, right) < 0.85f * 240.0f / frame_stretch_ || std::fabs(left - right) > 0.2f * std::max(left, right)) return false;
        const auto covered = [&](float x, float y) {
            for (std::size_t i = 0; i + 3u <= vertices.size(); i += 3u) {
                const Vertex *t = vertices.data() + i;
                const auto side = [&](const Vertex &a, const Vertex &b) { return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x); };
                const float a = side(t[0], t[1]), b = side(t[1], t[2]), c = side(t[2], t[0]);
                const float whole = a + b + c, seam = 1e-3f * std::fabs(whole); // a point on the seam of two triangles is in one
                if (whole == 0.0f) continue;
                const float turn = whole > 0.0f ? 1.0f : -1.0f;
                if (a * turn >= -seam && b * turn >= -seam && c * turn >= -seam) return true;
            }
            return false;
        };
        for (const float y : {8.0f, 72.0f, 136.0f, 200.0f, 264.0f}) {
            if (covered(240.0f, y) && !(covered(2.0f, y) && covered(478.0f, y))) return true;
        }
        return false;
    }

    // A finer sheet the game hangs on the camera, whatever its number of triangles (Freedom Unite's haze in the forest and
    // hills, areas 8 and 10: a trapezoid of 64, wider toward the bottom, about 40 units away): right in front of the camera,
    // all of it equally far, around the picture's middle and over all of its height. A beam of light or a cloud of dust in the
    // scene is farther away, or not flat, or not in the middle. One so wide that it covers the wider picture anyway stays.
    template <typename Vertex> [[nodiscard]] bool camera_sheet(std::span<const Vertex> vertices) const {
        if (vertices.size() <= 24) return false;
        const float far_as = vertices.front().inv_w;
        // 1: no depth at all. 3D sprites and points (particles) are drawn so, however far away they are.
        if (!(far_as > 1.0f / 60.0f) || far_as >= 1.0f) return false;
        for (const Vertex &v : vertices) {
            if (!(std::fabs(v.inv_w - far_as) <= 0.01f * far_as)) return false;
        }
        const Box b = box_of(vertices);
        const float width = b.x2 - b.x1;
        // As far to both sides, up to the picture's edges: triangles all outside are left out before, often on one side only.
        const float left = std::min(240.0f - b.x1, 240.0f), right = std::min(b.x2 - 240.0f, 240.0f);
        return b.y1 <= 4.0f && b.y2 >= 268.0f && std::fabs(left - right) <= 8.0f &&
               width >= 480.0f / frame_stretch_ * 0.9f && width <= 4.0f * 480.0f / frame_stretch_;
    }

    static constexpr float kThirdHudTop = 100.0f; // Portable 3rd's health bar, which reaches past the middle, is above this; the item panel's text below
    // In Portable 3rd all the names over the hunters may come in one draw, a letter of 8x14 every two triangles. Calls
    // f(first vertex, count, left, right) for each name; returns false, without a call, when the draw holds anything else.
    template <typename Vertex, typename F> static bool each_quest_name(std::span<const Vertex> batch, F f) {
        struct Name {
            std::size_t first, count;
            float x1, x2, y2;
        };
        std::vector<Name> found;
        if (batch.empty() || batch.size() % 6u != 0) return false;
        for (std::size_t i = 0; i < batch.size(); i += 6u) {
            const Box b = box_of(batch.subspan(i, 6u));
            if (std::fabs(b.x2 - b.x1 - 8.0f) > 0.6f || std::fabs(b.y2 - b.y1 - 14.0f) > 0.6f) return false;
            if (!found.empty() && std::fabs(found.back().y2 - b.y2) <= 0.6f && b.x1 >= found.back().x2 - 1.0f &&
                b.x1 <= found.back().x2 + 17.0f) {
                found.back().count += 6u;
                found.back().x2 = b.x2;
            } else {
                found.push_back({i, 6u, b.x1, b.x2, b.y2});
            }
        }
        for (const Name &n : found) f(n.first, n.count, n.x1, n.x2);
        return true;
    }

    template <typename Vertex> static void inset_texels(std::span<Vertex> vertices, const Batch2d &batch) {
        // A sized piece is drawn filtered: at its edges the filter would take half a texel from outside the piece,
        // which in the game's HUD textures is the next piece over, and left thin dark lines along the health and
        // stamina bars (issue #91). Each triangle's texture coordinates are pulled in by half a texel at its extremes,
        // so the filter stays inside the piece (a sprite's two triangles each span its whole rectangle).
        if (batch.tex_width > 0.0f && batch.tex_height > 0.0f) {
            const float half_u = 0.5f / batch.tex_width, half_v = 0.5f / batch.tex_height;
            for (std::size_t i = 0; i + 3u <= vertices.size(); i += 3u) {
                Vertex *t = vertices.data() + i;
                const float u_low = std::min({t[0].u, t[1].u, t[2].u}), u_high = std::max({t[0].u, t[1].u, t[2].u});
                const float v_low = std::min({t[0].v, t[1].v, t[2].v}), v_high = std::max({t[0].v, t[1].v, t[2].v});
                const bool wide = u_high - u_low > 2.0f * half_u * 2.0f, tall = v_high - v_low > 2.0f * half_v * 2.0f;
                for (int k = 0; k < 3; ++k) {
                    if (wide) t[k].u += t[k].u == u_low ? half_u : t[k].u == u_high ? -half_u : 0.0f;
                    if (tall) t[k].v += t[k].v == v_low ? half_v : t[k].v == v_high ? -half_v : 0.0f;
                }
            }
        }
    }

    // Widescreen, a flip on a backdrop: the backdrop itself, and what goes with it, whole pieces at a time. The rest is
    // placed as over 3D (place). Returns false for that, and when the flip is on none.
    template <typename Vertex> bool on_backdrop(std::span<Vertex> vertices, const Box &box, const Batch2d &batch, Placement &p) {
        if (map_stretch_ < kWorthWidening || batch.clear || batch.self_sampled || !batch.textured || vertices.empty() ||
            !is_shown(batch.target)) return false;
        const auto whole = [](const Box &b) { return b.x1 <= 0.5f && b.y1 <= 0.5f && b.x2 >= 479.5f && b.y2 >= 271.5f; };
        if (backdrop_ == Backdrop::none) {
            // It is the first thing drawn, under everything else.
            if (batch.backdrop == Backdrop::none || !whole(box) || frame_has_3d_ || under_way_) {
                under_way_ = true;
                return false;
            }
            // No 3D comes over the map, drawn at the narrower shape.
            if (batch.backdrop == Backdrop::map) frame_stretch_ = map_stretch_;
            if (frame_stretch_ < kWorthWidening) return false;
            backdrop_ = batch.backdrop;
        } else if (backdrop_ == Backdrop::map && batch.backdrop != Backdrop::map && whole(box)) {
            // Another picture over the map in the same flip (the first message after a loading screen): what follows lies on that.
            backdrop_ = Backdrop::picture;
        }
        // The part of the picture's height the wider view shows of it.
        const float part = 1.0f / frame_stretch_;
        float top = 0.5f - 0.5f * part;
        if (backdrop_ == Backdrop::map) top = std::min(kMapMarks - 0.5f * part, kMapBottom - part);
        top = std::max(top, 0.0f) * 272.0f;
        const auto with_it = [&](std::span<Vertex> piece) {
            for (Vertex &v : piece) v.y = (v.y - top) * frame_stretch_;
        };
        const auto narrowed = [&](std::span<Vertex> piece, float toward) {
            for (Vertex &v : piece) v.x = toward + (v.x - toward) * part;
        };
        p.moved = p.keep_scissor = true;
        if (whole(box)) {
            with_it(vertices);
            p.clamp = true;
            return true;
        }
        // A band across the screen in a small repeated pattern (the line below a menu's title) goes on in the same pattern.
        float u1 = vertices[0].u, u2 = u1;
        for (const Vertex &v : vertices) u1 = std::min(u1, v.u), u2 = std::max(u2, v.u);
        if (box.x1 <= 0.5f && box.x2 >= 479.5f && u2 - u1 > 1.5f) {
            const float middle = 0.5f * (u1 + u2);
            for (Vertex &v : vertices) v.u = middle + (v.u - middle) * frame_stretch_;
            return true;
        }
        if (backdrop_ != Backdrop::map) {
            p = {};
            return false;
        }
        // On the map: "Now Loading", from the map's own texture, stays in its corner, a line of text in the middle; the shapes
        // of the hunting ground and what marks the hunters' places on it go with the map.
        const std::size_t piece = vertices.size() % 6u == 0 ? 6u : vertices.size();
        for (std::size_t i = 0; i < vertices.size(); i += piece) {
            const std::span<Vertex> one = vertices.subspan(i, piece);
            const Box b = box_of(std::span<const Vertex>(one));
            const float w = b.x2 - b.x1, h = b.y2 - b.y1;
            if (batch.backdrop == Backdrop::map) narrowed(one, 480.0f);
            else if (h >= 13.0f && h <= 17.0f && w <= 0.7f * h) narrowed(one, 240.0f);
            else with_it(one);
        }
        inset_texels(vertices, batch);
        p.clamp = true;
        return true;
    }

    // For cut_to_black: whether a draw on a shown screen shows something, or darkens all of it as a fade does.
    void note_dark(const Box &box, const Batch2d &batch) {
        if (!is_shown(batch.target)) return;
        const bool whole = box.x1 <= 0.5f && box.y1 <= 0.5f && box.x2 >= 479.5f && box.y2 >= 271.5f;
        const bool black = !batch.textured && (batch.colour & 0x00F8F8F8u) == 0;
        if (batch.clear) {
            if (batch.clears_colour) (black && whole ? blacked_ : lit_) = true;
        } else {
            lit_ = true;
            if (black && whole && (batch.colour >> 24u) != 0) fading_ = true;
        }
    }

    static constexpr float kWorthWidening = 1.02f; // a view hardly wider than the PSP's screen: as it is
    // The loading map: where the middle of the hunting grounds' shapes lies, and where its frame at the bottom begins.
    static constexpr float kMapMarks = 0.62f, kMapBottom = 0.955f;

    void log_draw(const Box &box, const Batch2d &batch, std::size_t vertices, const char *note, const char *what) const;
    Placement place(const Box &box, const Batch2d &batch, int hud_size, std::size_t vertices, bool names);
    float quest_tag_anchor(float x1, float x2, float y2);
    bool leaves_out(const Box &piece, const Batch2d &batch);
    bool window_row(float x1, float y2, float x2) const;
    float tag_anchor(float x1, float y1, float x2, float y2, std::uint32_t layer);

    // Widescreen: this flip's stretch, whether 3D was drawn on a shown screen yet this flip (2D drawn after it is
    // narrowed), and whether the flip before had (2D drawn before this flip's 3D, a title over a model, follows it).
    float frame_stretch_ = 1.0f;
    bool hung_{};                 // the draw under way, and so the batch's draws, hang on the camera (begin_draw)
    std::uint32_t hung_vertices_{}; // where that draw's vertices are
    bool frame_has_3d_ = false;
    bool last_flip_had_3d_ = false;
    float map_stretch_ = 1.0f;             // the same for a loading screen's map: the whole view
    bool blacked_ = false, lit_ = false, fading_ = false; // note_dark, this flip
    bool last_lit_ = false;                // the last flip showed something, not being faded
    bool narrowed_ = false;                // 2D was narrowed this flip
    Backdrop backdrop_ = Backdrop::none;   // the picture this flip's screen is on
    bool under_way_ = false;               // something textured was drawn before one came
    // The skinned 3D of this flip on screen (hunters, Felynes, monsters), each draw's box in PSP pixels (a name tag sits
    // on a head), and the tags placed this flip: anchor, bottom, and the span of their pieces' middles.
    std::vector<std::array<float, 4>> figure_draws_;
    std::vector<std::array<float, 4>> tags_, last_tags_; // anchor, bottom, the span of the pieces' boxes; the last flip's
    std::vector<std::vector<float>> tag_pieces_, last_tag_pieces_; // each tag's pieces' left edges, by tags_' index
    std::vector<std::array<float, 4>> panels_; // this flip's big 2D draws (a window's background): text on them is no tag
    std::set<std::uint32_t> panel_layers_, last_panel_layers_; // the game's 2D layers that hold a window, this flip and the last
    std::vector<std::array<float, 3>> window_rows_, last_window_rows_; // lines of a window's text: bottom, left, right

    // HUD size. Each 2D draw of a shown screen is placed as it comes, from this flip's draws only: the game draws its
    // 2D in layers, and the quest HUD has two of its own, so nothing carries over from one flip to the next and
    // nothing jumps when a menu opens.
    enum class HudRight { unknown, map, items, menu };
    static constexpr std::uint32_t kNoLayer = 0xFFFFFFFFu;
    std::uint32_t hud_layer_ = kNoLayer;        // this flip's layer with the clock, the bars and the name plates
    // In a quest the other hunters' names over their heads come in the clock's layer (see quest_tag_letter): this flip's
    // names as drawn so far and the last flip's widths, in the order they come.
    struct QuestTag {
        float x1, x2, y2, anchor;
    };
    std::vector<QuestTag> quest_tags_, last_quest_tags_;
    std::vector<std::array<float, 4>> name_plates_; // this flip's name plates on the left, whose letters are the HUD's
    // Portable 3rd draws those names in the layer right before its HUD's: where the HUD was in the last flip.
    std::uint32_t third_hud_layer_ = kNoLayer, last_third_hud_layer_ = kNoLayer;
    std::optional<std::array<float, 2>> hud_icon_; // the middle of Portable 3rd's icon over the hunter, this flip
    std::uint32_t hud_seen_layer_ = kNoLayer;   // the layer of the last 2D draw placed
    HudRight hud_right_ = HudRight::unknown;    // where the layer after it is: in the minimap, in the item panel, or a menu
    Box hud_items_;                             // this flip's item panel so far
    std::array<std::uint32_t, 4> shown_{~0u, ~0u, ~0u, ~0u}; // the screens presented lately
    std::size_t shown_next_ = 0;

    // The display's setting (set_display), and with it what the layer under way is: see leaves_out.
    enum class Display { other, tags, prompt, hall_list };
    ScreenDisplay display_ = ScreenDisplay::all;
    std::vector<Box> pieces_;          // the batch's, where the game put them
    const char *placed_as_ = nullptr;  // what place() took the batch for; null: nothing it places
    std::uint32_t display_layer_ = kNoLayer, last_hud_layer_ = kNoLayer;
    Display display_part_ = Display::other;
    bool display_begun_ = false;       // a layer was drawn on this flip
    float prompt_right_ = 0.0f;

    // MHF_HUD_LOG
    bool log_ = false, log_flip_ = false;
    std::uint64_t log_every_ = 300;
    std::vector<Box> flip_boxes_; // this flip's 2D draws and where they went
    std::vector<const char *> flip_kinds_;
    bool corner_seen_ = false;
    std::uint64_t missed_logged_ = 0;
    std::size_t drawn_ = 0, after_3d_ = 0; // in the logged flip: 2D draws sized, 3D draws on a screen after them
};

} // namespace mhf::psp
