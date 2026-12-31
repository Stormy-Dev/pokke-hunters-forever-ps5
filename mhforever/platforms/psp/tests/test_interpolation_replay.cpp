// Frame interpolation's shared part (frontend/interpolation_replay.*): 2D pairing and the menus rule, the first design's
// placing again through an interpolated camera, the particle rule, the point history, the second design's draws made
// again between two flips, which flips are interpolated, and the slots in time. Scenes are made up, no game data.

#include "flat_map.hpp"
#include "interpolation_replay.hpp"

#include "check.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

using namespace mhf::psp;
using namespace mhf::psp::interpolation;

bool near(float a, float b, float tolerance = 0.01f) { return std::fabs(a - b) <= tolerance; }

ScreenVertex at(float x, float y, float u = 0.0f, float v = 0.0f) {
    ScreenVertex s{};
    s.x = x;
    s.y = y;
    s.u = u;
    s.v = v;
    s.inv_w = 1.0f;
    return s;
}

// A 2D quad (two triangles) at x, y.
std::vector<ScreenVertex> quad(float x, float y, float size = 8.0f) {
    return {at(x, y, 0, 0), at(x + size, y, 1, 0), at(x, y + size, 0, 1),
            at(x + size, y, 1, 0), at(x + size, y + size, 1, 1), at(x, y + size, 0, 1)};
}

// What the 2D analysis reads of a batch.
struct Setup2d {
    bool through{true};
    int texture{1};
};
struct Entry2d {
    Setup2d setup;
    std::vector<ScreenVertex> vertices;
};
const auto same_2d = [](const Entry2d &a, const Entry2d &b) {
    return a.vertices.size() == b.vertices.size() && a.setup.texture == b.setup.texture;
};
const auto counted = [](const Entry2d &e) { return e.setup.texture != 0; };

// The GE's vertex as the templates read it.
struct FakeVertex {
    float u{}, v{}, r{}, g{}, b{}, a{}, sr{}, sg{}, sb{}, fog{1};
    float world[3]{};
    std::uint32_t source{};
};

// A perspective projection as the GE holds it (column-major; w = -z) and a viewport centred in the GE's space.
std::array<float, 16> perspective() {
    std::array<float, 16> p{};
    p[0] = 1.0f;
    p[5] = 1.0f;
    p[10] = -1.0f;
    p[11] = -1.0f;
    p[14] = -2.0f;
    return p;
}
constexpr std::array<float, 8> kViewport = {240.0f, -136.0f, 32767.0f, 2048.0f, 2048.0f, 32767.0f, 1808.0f, 1912.0f};

// A draw of a small triangle mesh at world position (x, 0, z): its summary and its triangle, the model being one
// triangle around the origin.
struct MadeDraw {
    gpu::DrawInfo info;
    RawTriangle triangle;
};
MadeDraw made_draw(std::uint32_t address, float x, float z) {
    MadeDraw d{};
    d.info.vertex_address = address;
    d.info.count = 3;
    d.info.primitive = 3;
    d.info.target = 0;
    d.info.world = {1, 0, 0, 0, 1, 0, 0, 0, 1, x, 0, z};
    d.info.view = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    d.info.projection = perspective();
    d.info.viewport = kViewport;
    const float model[3][3] = {{-1, -1, 0}, {1, -1, 0}, {0, 1, 0}};
    for (int i = 0; i < 3; ++i) {
        RawVertex &r = d.triangle.v[i];
        r.world[0] = model[i][0] + x;
        r.world[1] = model[i][1];
        r.world[2] = model[i][2] + z;
        r.color[3] = 255;
        r.fog = 1.0f;
    }
    return d;
}

// One flip of the made-up scene: eight still pieces of scenery and one object at `object_x`. Records it into `replay`
// and returns its one 3D batch.
std::vector<RawTriangle> record_flip(Replay &replay, float object_x, float shift = 0.0f) {
    std::vector<RawTriangle> batch;
    for (std::uint32_t i = 0; i < 9; ++i) {
        const MadeDraw d = i < 8 ? made_draw(0x1000u + i * 0x100u, shift - 40.0f + 10.0f * static_cast<float>(i), -200.0f)
                                 : made_draw(0x9000u, shift + object_x, -100.0f);
        replay.record_draw(d.info);
        RawTriangle t = d.triangle;
        t.draw = static_cast<std::uint32_t>(replay.recording.size() - 1);
        replay.recording.back().world_sum = {t.v[0].world[0] + t.v[1].world[0] + t.v[2].world[0], 0.0f, 3.0f * d.info.world[11]};
        replay.recording.back().world_points = 3;
        batch.push_back(t);
    }
    return batch;
}

// One flip of the same eight pieces of scenery and instances of one skinned mesh (a hunter's fists, a herd): the same
// vertices and world matrix, only the bones placing each where it is (at x = `xs`, depth 100). Records it into `replay`
// and returns its one 3D batch, the scenery's triangles first.
std::vector<RawTriangle> record_instances(Replay &replay, const std::vector<float> &xs) {
    std::vector<RawTriangle> batch;
    for (std::size_t i = 0; i < 8u + xs.size(); ++i) {
        const bool instance = i >= 8u;
        MadeDraw d = instance ? made_draw(0xA000u, xs[i - 8u], -100.0f)
                              : made_draw(0x1000u + static_cast<std::uint32_t>(i) * 0x100u, -40.0f + 10.0f * static_cast<float>(i), -200.0f);
        if (instance) {
            d.info.vertex_type = 1u << 9u; // 8-bit bone weights: skinned
            d.info.world[9] = 0.0f;         // the world matrix every instance shares; the points carry the bones' place
        }
        replay.record_draw(d.info);
        RawTriangle t = d.triangle;
        t.draw = static_cast<std::uint32_t>(replay.recording.size() - 1);
        replay.recording.back().world_sum = {t.v[0].world[0] + t.v[1].world[0] + t.v[2].world[0], 0.0f, 3.0f * d.info.world[11]};
        replay.recording.back().world_points = 3;
        batch.push_back(t);
    }
    return batch;
}

// Effects: clouds of one mesh (a shared one when there are several), one triangle each, standing at x = `xs`, `alpha` strong. Recorded
// after the scenery of record_flip as the draws from 9 on; returns their batch.
struct Batch3d {
    struct {
        bool through;
    } setup;
    bool raw_complete;
    std::vector<RawTriangle> raw;
    BatchView::Fade fade{BatchView::Fade::None};
    std::uint64_t state{};
};
const auto look = [](const Batch3d &e, BatchView &view) { view.fade = e.fade, view.state = e.state; };
Batch3d record_clouds(Replay &replay, const std::vector<float> &xs, std::uint8_t alpha, BatchView::Fade fade = BatchView::Fade::Alpha,
                      std::uint64_t state = 7, std::uint32_t address = 0xC000u) {
    Batch3d batch{{false}, true, {}, fade, state};
    for (const float x : xs) {
        const MadeDraw d = made_draw(address, x, -100.0f);
        replay.record_draw(d.info);
        RawTriangle t = d.triangle;
        t.draw = static_cast<std::uint32_t>(replay.recording.size() - 1);
        for (RawVertex &v : t.v) v.color[0] = 100, v.color[3] = alpha;
        add_world_points(replay.recording.back(), t.v[0].world, t.v[1].world, t.v[2].world);
        batch.raw.push_back(t);
    }
    return batch;
}
// Where the first corner of a cloud at x is on the screen.
float cloud_at(float x) { return 240.0f + (x - 1.0f) / 100.0f * 240.0f; }
// What the pictures show of the flip's last batch, the clouds.
std::vector<ScreenVertex> clouds_shown(const Replay &replay) {
    std::vector<ScreenVertex> out;
    for (std::size_t k = replay.first_chunk[1]; k < replay.chunks.size(); ++k) {
        const std::span<const ScreenVertex> placed = replay.placed(k);
        out.insert(out.end(), placed.begin(), placed.end());
    }
    return out;
}
// Two flips, the clouds at `then` in the first and at `now` in the second, ready to be placed.
void two_flips(Replay &replay, std::vector<Batch3d> &before, std::vector<Batch3d> &after, const std::vector<float> &then,
               const std::vector<float> &now, BatchView::Fade fade = BatchView::Fade::Alpha, std::uint64_t state_now = 7,
               std::uint8_t alpha_now = 200, std::uint32_t address_now = 0xC000u) {
    before = {{{false}, true, record_flip(replay, 5.0f)}};
    before.push_back(record_clouds(replay, then, 200, fade));
    replay.match(0);
    after = {{{false}, true, record_flip(replay, 5.0f)}};
    after.push_back(record_clouds(replay, now, alpha_now, fade, state_now, address_now));
    replay.match(0);
    MHF_CHECK(replay.ready);
    replay.prepare(views_of(after, look), views_of(before, look));
}

} // namespace

int main() {
    // Effects without a partner fade between two flips instead of appearing and vanishing at the flip.
    {
        using Fade = BatchView::Fade;
        std::vector<Batch3d> before, after;
        { // a new cloud: evenly, a quarter more in each picture, where it is
            Replay replay;
            two_flips(replay, before, after, {}, {10.0f});
            MHF_CHECK(replay.softened());
            for (const float t : {0.25f, 0.5f, 0.75f, 1.0f}) {
                replay.place_at(t);
                const auto shown = clouds_shown(replay);
                MHF_CHECK(shown.size() == 3 && near(shown[0].x, cloud_at(10.0f), 0.05f) && shown[0].color[3] == static_cast<int>(200.0f * t + 0.5f) &&
                          shown[0].color[0] == 100);
                MHF_CHECK(replay.placed(0).size() == 27 && replay.placed(0)[0].color[3] == 255); // the scenery stays
            }
        }
        { // light that is added: its colours, not its alpha
            Replay replay;
            two_flips(replay, before, after, {}, {10.0f}, Fade::Colour);
            replay.place_at(0.25f);
            const auto shown = clouds_shown(replay);
            MHF_CHECK(shown.size() == 3 && shown[0].color[0] == 25 && shown[0].color[3] == 200);
        }
        { // Khezu's lightning: a bolt gone and another 300 away, a pair refused: the new one as the flip drew it, once, none sweeps across
            Replay replay;
            two_flips(replay, before, after, {0.0f, -40.0f}, {0.0f, 260.0f});
            for (const float t : {0.25f, 0.5f, 0.75f, 1.0f}) {
                replay.place_at(t);
                const auto shown = clouds_shown(replay);
                MHF_CHECK(shown.size() == 6 && near(shown[3].x, cloud_at(260.0f), 0.05f) && shown[0].color[3] == 200 && shown[3].color[3] == 200);
            }
        }
        { // one that ended: less of it in each picture, where it was
            Replay replay;
            two_flips(replay, before, after, {0.0f, -40.0f}, {0.0f});
            for (const float t : {0.25f, 0.5f, 0.75f}) {
                replay.place_at(t);
                const auto shown = clouds_shown(replay);
                MHF_CHECK(shown.size() == 6);
                if (shown.size() != 6) continue;
                MHF_CHECK(near(shown[0].x, cloud_at(0.0f), 0.05f) && shown[0].color[3] == 200); // the one that stayed
                MHF_CHECK(near(shown[3].x, cloud_at(-40.0f), 0.05f) && shown[3].color[3] == static_cast<int>(200.0f * (1.0f - t) + 0.5f));
            }
            replay.place_at(1.0f); // the flip as it was drawn
            MHF_CHECK(clouds_shown(replay).size() == 3);
        }
        { // a cloud that stays the same, drawn from other points in the second flip: as strong in every picture, drawn once
            Replay replay;
            two_flips(replay, before, after, {10.0f}, {10.2f}, Fade::Alpha, 7, 200, 0xC800u);
            MHF_CHECK(replay.ready && !replay.softened());
            for (const float t : {0.25f, 0.5f, 0.75f, 1.0f}) {
                replay.place_at(t);
                const auto shown = clouds_shown(replay);
                MHF_CHECK(shown.size() == 3 && shown[0].color[3] == 200);
            }
        }
        { // one the game itself begins faintly is left as it is
            Replay replay;
            two_flips(replay, before, after, {}, {10.0f}, Fade::Alpha, 7, 20);
            replay.place_at(0.25f);
            const auto shown = clouds_shown(replay);
            MHF_CHECK(shown.size() == 3 && shown[0].color[3] == 20);
        }
        { // clouds that move on by less than the limit are pairs: they move, at their full strength
            Replay replay;
            two_flips(replay, before, after, {0.0f, -80.0f}, {20.0f, -60.0f});
            MHF_CHECK(!replay.softened() && replay.effects_change()); // the shadows' mask goes with them
            replay.place_at(0.5f);
            const auto shown = clouds_shown(replay);
            MHF_CHECK(shown.size() == 6 && near(shown[0].x, cloud_at(10.0f), 0.05f) && near(shown[3].x, cloud_at(-70.0f), 0.05f) &&
                      shown[0].color[3] == 200 && shown[3].color[3] == 200);
        }
        { // what is not an effect appears as before, and what ended is not drawn again
            Replay replay;
            two_flips(replay, before, after, {0.0f, -40.0f}, {0.0f}, Fade::None);
            MHF_CHECK(!replay.softened() && !replay.effects_change());
            replay.place_at(0.25f);
            MHF_CHECK(clouds_shown(replay).size() == 3);
        }
        { // no batch of the same state: what ended cannot be drawn
            Replay replay;
            two_flips(replay, before, after, {0.0f, -40.0f}, {0.0f}, Fade::Alpha, 8);
            replay.place_at(0.25f);
            MHF_CHECK(clouds_shown(replay).size() == 3);
        }
        { // no more than so many triangles of what ended
            Replay replay;
            std::vector<float> many{0.0f};
            for (int i = 0; i < 1500; ++i) many.push_back(-0.05f * static_cast<float>(i));
            // Too many draws without a partner would be a cut.
            replay.cut_thresholds.min_matched_fraction = 0.0f;
            two_flips(replay, before, after, many, {0.0f});
            replay.place_at(0.5f);
            MHF_CHECK(clouds_shown(replay).size() == 3u + 3u * 1024u);
        }
    }
    // ---- 2D: a sprite that slid rigidly is blended, one that stretched or jumped is refused.
    {
        const std::vector<ScreenVertex> before = quad(100, 100), slid = quad(108, 100);
        MHF_CHECK(classify_triangle(before.data(), slid.data()) == Move::Blend);
        MHF_CHECK(classify_triangle(before.data(), before.data()) == Move::Still);
        const std::vector<ScreenVertex> jumped = quad(200, 100);
        MHF_CHECK(classify_triangle(before.data(), jumped.data()) == Move::Refuse);
        std::vector<ScreenVertex> stretched = quad(100, 100);
        stretched[1].x += 4.0f;
        MHF_CHECK(classify_triangle(before.data(), stretched.data()) == Move::Refuse);
        std::vector<ScreenVertex> retextured = quad(100, 100);
        retextured[0].u = 0.5f;
        MHF_CHECK(classify_triangle(before.data(), retextured.data()) == Move::Refuse);

        std::vector<ScreenVertex> out = slid;
        blend_vertices(before, out, 0.25f);
        MHF_CHECK(near(out[0].x, 102.0f) && near(out[4].x, 110.0f) && near(out[0].y, 100.0f));
    }

    // ---- 2D pairing: batches pair by state in order (looking ahead), and the changed sprites are counted.
    {
        std::vector<Entry2d> before = {{{}, quad(10, 10)}, {{true, 2}, quad(50, 10)}, {{}, quad(90, 10)}};
        std::vector<Entry2d> now = {{{}, quad(12, 10)}, {{}, quad(92, 10)}};
        std::vector<int> partner;
        const std::size_t changed = analyze_2d(now, before, partner, same_2d, counted);
        MHF_CHECK(partner.size() == 2 && partner[0] == 0 && partner[1] == 2);
        MHF_CHECK(changed == 1); // the vanished quad: one sprite
        // 2D after a 3D scene (a name tag over many 3D batches): looking ahead counts the 2D only, so it still pairs.
        std::vector<Entry2d> scene_before(10, Entry2d{{false, 1}, quad(0, 0)}), scene_now(12, Entry2d{{false, 1}, quad(0, 0)});
        scene_before.push_back({{}, quad(200, 100)});
        scene_now.push_back({{}, quad(206, 102)});
        analyze_2d(scene_now, scene_before, partner, same_2d, counted);
        MHF_CHECK(partner.size() == 13 && partner[12] == 10);
        // A list of items whose icons all jumped: more than kMaxChangedSprites.
        std::vector<Entry2d> list_before, list_now;
        for (int i = 0; i < 8; ++i) {
            list_before.push_back({{}, quad(10, 10.0f + 20.0f * static_cast<float>(i))});
            list_now.push_back({{}, quad(10, 100.0f + 20.0f * static_cast<float>(i))});
        }
        MHF_CHECK(analyze_2d(list_now, list_before, partner, same_2d, counted) > kMaxChangedSprites);
        // Untextured 2D does not count.
        for (Entry2d &e : list_now) e.setup.texture = 0;
        for (Entry2d &e : list_before) e.setup.texture = 0;
        MHF_CHECK(analyze_2d(list_now, list_before, partner, same_2d, counted) == 0);
    }

    // ---- The first design: a point placed through a camera between two flips, moved back toward where it was.
    {
        Camera a;
        a.view = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        a.proj = perspective();
        a.viewport = kViewport;
        Camera b = a;
        b.view[9] = -20.0f; // the camera moved 20 to the right: the world moved left
        const std::vector<Camera> before_list = {a};
        MHF_CHECK(continued_camera(b, before_list) == &before_list[0]);
        Camera turned = b;
        turned.view = {0, 0, 1, 0, 1, 0, -1, 0, 0, 0, 0, 0}; // a quarter turn: a cut
        MHF_CHECK(continued_camera(turned, before_list) == nullptr);

        const Camera half = between(a, b, 0.5f);
        MHF_CHECK(near(half.view[9], -10.0f));
        const float p[3] = {0.0f, 0.0f, -100.0f};
        float out[4];
        MHF_CHECK(project(a, p, out) && near(out[0], 240.0f) && near(out[1], 136.0f));
        const float behind[3] = {0.0f, 0.0f, 100.0f};
        MHF_CHECK(!project(a, behind, out));
        // A point that moved 10 on its own between the flips: at t = 0.5 it is 5 back, seen through the half camera.
        const float was[3] = {-10.0f, 0.0f, -100.0f};
        MHF_CHECK(place(p, was, half, 0.5f, out));
        MHF_CHECK(near(out[0], 240.0f + (-5.0f - 10.0f) / 100.0f * 240.0f));

        // place_again: a triangle of three recorded points, all with the camera; one without a camera stays put.
        std::vector<Origin> origins(3);
        std::vector<ScreenVertex> vertices(3);
        for (int i = 0; i < 3; ++i) {
            origins[i].x_world[0] = origins[i].y_world[0] = static_cast<float>(i);
            origins[i].x_world[2] = origins[i].y_world[2] = -100.0f;
            origins[i].camera = 0;
            vertices[i] = at(-1.0f, -1.0f);
        }
        place_again(origins, {half}, vertices, 0.5f);
        MHF_CHECK(near(vertices[0].x, 240.0f - 0.1f * 240.0f) && near(vertices[0].y, 136.0f));
        origins[1].camera = kNoCamera;
        for (ScreenVertex &v : vertices) v = at(-1.0f, -1.0f);
        place_again(origins, {half}, vertices, 0.5f);
        MHF_CHECK(near(vertices[0].x, -1.0f)); // the whole triangle stays where it was drawn
    }

    // ---- Camera list: the same camera found again, a new one added.
    {
        std::vector<Camera> cameras;
        Camera c;
        c.proj = perspective();
        MHF_CHECK(camera_index(cameras, c, kNoCamera) == 0);
        Camera d = c;
        d.view[9] = 1.0f;
        MHF_CHECK(camera_index(cameras, d, 0) == 1);
        MHF_CHECK(camera_index(cameras, c, 1) == 0 && cameras.size() == 2);
    }

    // ---- Origins, raw triangles and the point history.
    {
        FakeVertex a, b, c;
        a.world[0] = 1.0f;
        a.source = 0x08800000u;
        b.world[1] = 2.0f;
        b.source = 0x08800010u;
        c.world[2] = 3.0f;
        c.r = 255.0f;
        c.a = 128.0f;
        const Origin o = origin_of(a, b, 4, true, 7);
        MHF_CHECK(o.x_key == ((7ull << 32u) | 0x08800000u) && o.y_key == ((7ull << 32u) | 0x08800010u));
        MHF_CHECK(o.camera == 4 && o.sprite && o.x_world[0] == 1.0f && o.y_world[1] == 2.0f);
        MHF_CHECK(origin_of(c, c, 0, false, 7).x_key == 0); // made up by clipping: no identity

        DrawSummary summary{};
        const RawTriangle flat = raw_triangle(a, b, c, true, 5, summary);
        MHF_CHECK(flat.draw == 5 && flat.v[0].color[0] == 255 && flat.v[0].color[3] == 128); // the last vertex's colour
        MHF_CHECK(summary.world_points == 3 && near(summary.world_sum[0], 1.0f) && near(summary.world_sum[2], 3.0f));
        const RawTriangle smooth = raw_triangle(a, b, c, false, 5, summary);
        MHF_CHECK(smooth.v[0].color[0] == 0 && smooth.v[2].color[0] == 255 && summary.world_points == 6);

        PointHistory history;
        std::vector<Origin> before = {origin_of(a, a, 0, false, 7)};
        history.reset(before.size() * 2);
        history.add(before);
        FakeVertex moved = a;
        moved.world[0] = 4.0f;
        std::vector<Origin> now = {origin_of(moved, moved, 0, false, 7), origin_of(b, b, 0, false, 7)};
        history.recall(now);
        MHF_CHECK(now[0].x_moved && near(now[0].x_before[0], 1.0f) && !now[1].x_moved);
    }

    // ---- Particles: a piece whose triangle jumped far is unpaired as a whole, a layer that shifted keeps its pairing.
    {
        const auto triangle = [](float x, float was_x, std::uint64_t first_key) {
            std::vector<Origin> t(3);
            for (int i = 0; i < 3; ++i) {
                t[i].x_world[0] = x + static_cast<float>(i);
                t[i].x_world[1] = static_cast<float>(i % 2);
                t[i].x_before[0] = was_x + static_cast<float>(i);
                t[i].x_before[1] = static_cast<float>(i % 2);
                t[i].x_moved = t[i].y_moved = true;
                t[i].x_key = first_key + static_cast<std::uint64_t>(i);
            }
            return t;
        };
        std::vector<Origin> origins = triangle(100.0f, 0.0f, 10); // jumped 100, far more than its size
        const std::vector<Origin> joined = triangle(101.0f, 1.0f, 12); // shares key 12 with the first: one piece
        origins.insert(origins.end(), joined.begin(), joined.end());
        const std::vector<Origin> layer = triangle(50.5f, 50.0f, 100); // shifted a little
        origins.insert(origins.end(), layer.begin(), layer.end());
        unpair_jumping_particles(origins);
        MHF_CHECK(!origins[0].x_moved && !origins[3].x_moved && !origins[5].y_moved);
        MHF_CHECK(origins[6].x_moved && origins[8].x_moved);
    }

    // ---- Which flips are interpolated.
    {
        const auto no_menus = [] { return false; };
        MHF_CHECK(classify_flip(false, false, 33.0, false, no_menus) == PacingEvent::NoPrevious);
        MHF_CHECK(classify_flip(true, true, 33.0, false, no_menus) == PacingEvent::CopyOrSelfSample);
        MHF_CHECK(classify_flip(true, false, 16.0, false, no_menus) == PacingEvent::TooFast);
        MHF_CHECK(classify_flip(true, false, 200.0, false, no_menus) == PacingEvent::LongGap);
        MHF_CHECK(classify_flip(true, false, 33.0, true, no_menus) == PacingEvent::EmptyTape);
        MHF_CHECK(classify_flip(true, false, 33.0, false, [] { return true; }) == PacingEvent::ChangedSprites);
        MHF_CHECK(classify_flip(true, false, 33.0, false, no_menus) == PacingEvent::Scheduled);
        bool asked = false;
        (void)classify_flip(true, false, 10.0, false, [&] { return asked = true; });
        MHF_CHECK(!asked); // the 2D is only analysed when nothing else decided
    }

    // ---- Slots in time: at 4x, pictures sit on quarters of the flip, one step behind; late ones on the nearest slot.
    {
        using namespace std::chrono;
        Pacing pacing;
        const steady_clock::time_point start{};
        pacing.begin(start, milliseconds(40), 4);
        MHF_CHECK(pacing.active && pacing.next_due == start && pacing.step == milliseconds(10));
        MHF_CHECK(near(pacing.phase_at(start), 0.25f));
        MHF_CHECK(near(pacing.phase_at(start + milliseconds(11)), 0.5f));
        MHF_CHECK(near(pacing.phase_at(start + milliseconds(30)), 1.0f));
        pacing.schedule_next(start + milliseconds(1));
        MHF_CHECK(pacing.next_due == start + milliseconds(10));
        pacing.schedule_next(start + milliseconds(26)); // late: the next slot is 30, but the flip's own picture is due then
        MHF_CHECK(pacing.next_due == start + milliseconds(30));
        pacing.schedule_next(start + milliseconds(12));
        MHF_CHECK(pacing.next_due == start + milliseconds(20)); // the nearest slot is 10, so the next one is 20
        pacing.schedule_next(start + milliseconds(35));
        MHF_CHECK(pacing.next_due == start + milliseconds(30)); // never after the flip's own picture
    }

    // ---- A late first picture moves the flip's slots with it (up to three quarters of a step): none is lost.
    {
        using namespace std::chrono;
        Pacing pacing;
        const steady_clock::time_point start{};
        pacing.begin(start, milliseconds(40), 4);
        pacing.anchor(start + milliseconds(6)); // 6 ms late: once rounded to the second slot, now the first
        MHF_CHECK(pacing.start == start + milliseconds(6));
        MHF_CHECK(near(pacing.phase_at(start + milliseconds(6)), 0.25f));
        pacing.schedule_next(start + milliseconds(6));
        MHF_CHECK(pacing.next_due == start + milliseconds(16));
        pacing.anchor(start + milliseconds(16)); // only the first picture anchors
        MHF_CHECK(pacing.start == start + milliseconds(6));
        MHF_CHECK(near(pacing.phase_at(start + milliseconds(16)), 0.5f));
        pacing.schedule_next(start + milliseconds(16));
        pacing.schedule_next(start + milliseconds(26));
        MHF_CHECK(pacing.next_due == start + milliseconds(36)); // the flip's own picture, before the next flip at 40
        Pacing later;
        later.begin(start, milliseconds(40), 4);
        later.anchor(start + milliseconds(25)); // very late: by three quarters of a step at most
        MHF_CHECK(later.start == start + microseconds(7500));
        Pacing on_time;
        on_time.begin(start, milliseconds(40), 4);
        on_time.anchor(start);
        MHF_CHECK(on_time.start == start && on_time.next_due == start);
    }

    // ---- The second design: two flips of a still scene with one object that moved 10 to the right. Halfway, the
    // object's triangle is 5 back and the scenery where it was.
    {
        Replay replay;
        if (replay.enabled) {
            const std::vector<RawTriangle> first = record_flip(replay, 0.0f);
            replay.match(0);
            MHF_CHECK(!replay.ready); // nothing before it
            const std::vector<RawTriangle> second = record_flip(replay, 10.0f);
            replay.match(0);
            MHF_CHECK(replay.ready);
            struct Batch {
                struct {
                    bool through;
                } setup;
                bool raw_complete;
                std::vector<RawTriangle> raw;
            };
            const std::vector<Batch> now = {{{false}, true, second}}, before = {{{false}, true, first}};
            replay.prepare(views_of(now), views_of(before));
            MHF_CHECK(replay.prepared && replay.chunks.size() == 1 && replay.first_chunk.size() == 1);
            replay.place_at(0.5f);
            const std::span<const ScreenVertex> out = replay.placed(0);
            MHF_CHECK(out.size() == 27);
            if (out.size() == 27) {
                // The object's first point: world x 10 - 1 now, 5 - 1 halfway, at depth 100.
                MHF_CHECK(near(out[24].x, 240.0f + 4.0f / 100.0f * 240.0f, 0.05f));
                // A piece of scenery: x -40 - 1 at depth 200, as in both flips.
                MHF_CHECK(near(out[0].x, 240.0f - 41.0f / 200.0f * 240.0f, 0.05f));
            }
            replay.place_at(1.0f);
            if (replay.placed(0).size() == 27) MHF_CHECK(near(replay.placed(0)[24].x, 240.0f + 9.0f / 100.0f * 240.0f, 0.05f));
            // What fades does so evenly: a piece that stands still and goes from 200 to 100 is at 150 halfway, and at each other moment
            // its own (it is not kept as a still chunk).
            {
                std::vector<RawTriangle> bright = first, dim = second;
                for (int i = 0; i < 3; ++i) bright[0].v[i].color[3] = 200, dim[0].v[i].color[3] = 100;
                const std::vector<Batch> then = {{{false}, true, bright}}, shown = {{{false}, true, dim}};
                replay.prepare(views_of(shown), views_of(then));
                for (const float moment : {0.25f, 0.5f, 1.0f}) {
                    replay.place_at(moment);
                    MHF_CHECK(replay.placed(0).size() == 27 && replay.placed(0)[0].color[3] == static_cast<int>(200.5f - 100.0f * moment));
                }
            }
            // A wall beside the camera with one corner low and close to the eye (the one of test_ge_vertices.cpp): left out
            // whole in the PSP's space, kept in a wide picture's, and clipped as ever once the corner is behind the near plane.
            for (const float close : {2.0f, 0.5f}) {
                std::vector<RawTriangle> walled = second;
                const float corners[3][3] = {{-2.0f, -50.0f, -close}, {-40.0f, 40.0f, -100.0f}, {30.0f, -10.0f, -100.0f}};
                for (int i = 0; i < 3; ++i) std::copy(corners[i], corners[i] + 3, walled[0].v[i].world);
                const std::vector<Batch> wall = {{{false}, true, walled}};
                for (const float times : {1.0f, 4.0f}) {
                    replay.guard_band = gpu::wider_band(times);
                    replay.prepare(views_of(wall), views_of(before));
                    replay.place_at(1.0f);
                    MHF_CHECK(replay.placed(0).size() == (close < 1.0f ? 30u : times > 1.0f ? 27u : 24u));
                }
            }
            replay.guard_band = {};
            // A third flip where everything jumped far: a cut, not blended.
            (void)record_flip(replay, 10.0f, 5000.0f);
            replay.match(0);
            MHF_CHECK(!replay.ready);
        }
    }

    // ---- A figure's light (worked out once a flip, in its colours) goes as evenly as the figure moves, however many triangles
    // it has: from 200 to 100, and its shine from 40 to 80. The scenery beside it keeps its own; with lit_pairs off it steps.
    for (const bool even : {true, false}) {
        Replay replay;
        replay.lit_pairs = even;
        const auto lit = [&](std::uint8_t colour, std::uint8_t shine) {
            std::vector<RawTriangle> batch = record_instances(replay, {10.0f});
            RawTriangle t = batch.back();
            for (RawVertex &v : t.v) {
                for (int c = 0; c < 3; ++c) v.color[c] = colour, v.spec[c] = shine;
            }
            batch.back() = t;
            batch.insert(batch.end(), 199, t);
            return batch;
        };
        if (!replay.enabled) break;
        const std::vector<RawTriangle> first = lit(200, 40);
        replay.match(0);
        const std::vector<RawTriangle> second = lit(100, 80);
        replay.match(0);
        const std::vector<Batch3d> shown = {{{false}, true, second}}, before = {{{false}, true, first}};
        replay.prepare(views_of(shown), views_of(before));
        for (const float moment : {0.25f, 0.5f, 0.75f, 1.0f}) {
            replay.place_at(moment);
            const std::span<const ScreenVertex> out = replay.placed(0);
            MHF_CHECK(out.size() == 3u * 208u);
            if (out.size() != 3u * 208u) break;
            const float t = even ? moment : 1.0f;
            for (const std::size_t at : {std::size_t{24}, out.size() - 1}) {
                MHF_CHECK(out[at].color[0] == static_cast<int>(200.5f - 100.0f * t) && out[at].spec[0] == static_cast<int>(40.5f + 40.0f * t));
            }
            MHF_CHECK(out[0].color[0] == second[0].v[0].color[0]);
        }
    }

    // ---- Two fists (one skinned mesh drawn twice) that each moved 25 toward the other in one flip: far more than half
    // their size (2), and over half the way to the other fist's old place (35), so neither the point check nor the
    // nearest-instance rule takes them. Drawn as often and in the same order in both flips, each is its partner's
    // model all the same, and is blended point by point: halfway, it is halfway. Five instances moving so (a herd, each
    // 25 toward a neighbour 60 away) are too many to trust the order: they move as a whole and stay where the shown flip
    // drew them.
    {
        struct Batch {
            struct {
                bool through;
            } setup;
            bool raw_complete;
            std::vector<RawTriangle> raw;
        };
        const auto run = [](const std::vector<float> &then, const std::vector<float> &now, std::vector<bool> &deformed,
                            std::vector<float> &halfway_x, std::vector<std::int32_t> partners = {}) {
            Replay replay;
            if (!replay.enabled) return false;
            const std::vector<RawTriangle> first = record_instances(replay, then);
            replay.match(0);
            const std::vector<RawTriangle> second = record_instances(replay, now);
            replay.match(0);
            MHF_CHECK(replay.ready && replay.camera_motion.valid);
            const std::vector<Batch> shown = {{{false}, true, second}}, before = {{{false}, true, first}};
            replay.prepare(views_of(shown), views_of(before));
            replay.place_at(0.5f);
            const std::span<const ScreenVertex> out = replay.placed(0);
            MHF_CHECK(replay.prepared && out.size() == 3u * (8u + now.size()));
            if (out.size() != 3u * (8u + now.size())) return false;
            for (std::size_t k = 0; k < now.size(); ++k) {
                // each its own instance (or the one given)
                MHF_CHECK(replay.older_of[8u + k] == (partners.empty() ? static_cast<std::int32_t>(8u + k) : partners[k]));
                deformed.push_back(replay.draws[8u + k].deform);
                halfway_x.push_back(out[3u * (8u + k)].x);
            }
            return true;
        };
        // The screen's x of an instance's first point (model x -1) at x `x`, depth 100.
        const auto screen_x = [](float x) { return 240.0f + (x - 1.0f) / 100.0f * 240.0f; };
        std::vector<bool> deformed;
        std::vector<float> halfway;
        if (run({-30.0f, 30.0f}, {-5.0f, 5.0f}, deformed, halfway)) {
            MHF_CHECK(deformed.size() == 2u && deformed[0] && deformed[1]);
            MHF_CHECK(near(halfway[0], screen_x(-17.5f), 0.05f) && near(halfway[1], screen_x(17.5f), 0.05f));
        }
        // The two sides of a model drawn the other way round in the next flip (Rajang's mirrored manes: the left one
        // first, then the right one first): each still pairs with itself, the nearer, not with the one drawn in its
        // place, which would blend it across the picture (a ghost of it for the pictures between).
        deformed.clear();
        halfway.clear();
        if (run({-30.0f, 30.0f}, {33.0f, -28.0f}, deformed, halfway, {9, 8})) {
            MHF_CHECK(deformed.size() == 2u && deformed[0] && deformed[1]);
            MHF_CHECK(near(halfway[0], screen_x(31.5f), 0.05f) && near(halfway[1], screen_x(-29.0f), 0.05f));
        }
        deformed.clear();
        halfway.clear();
        const std::vector<float> herd_then = {-120.0f, -60.0f, 0.0f, 60.0f, 120.0f}, herd_now = {-95.0f, -85.0f, 25.0f, 35.0f, 95.0f};
        if (run(herd_then, herd_now, deformed, halfway)) {
            bool none = deformed.size() == herd_now.size(), shown_place = none;
            for (std::size_t k = 0; k < deformed.size(); ++k) {
                none = none && !deformed[k];
                shown_place = shown_place && near(halfway[k], screen_x(herd_now[k]), 0.05f);
            }
            MHF_CHECK(none && shown_place);
        }
    }

    // The pictures a flip can afford: x4 when they are cheap, x2 (still even on a 120 Hz display) when three do not fit
    // in half of the flip, none when one does not; going back up needs headroom.
    {
        MHF_CHECK(affordable_factor(4, 4, 1.5, 33.3) == 4);
        MHF_CHECK(affordable_factor(4, 4, 6.0, 33.3) == 2);
        MHF_CHECK(affordable_factor(4, 4, 20.0, 33.3) == 1);
        MHF_CHECK(affordable_factor(4, 2, 5.4, 33.3) == 2);  // fits x4 only without the headroom
        MHF_CHECK(affordable_factor(4, 4, 5.4, 33.3) == 4);
        MHF_CHECK(affordable_factor(6, 6, 5.0, 33.3) == 3);  // 180: five do not fit, two do
        MHF_CHECK(affordable_factor(4, 4, 0.0, 33.3) == 4);  // nothing measured yet
        MHF_CHECK(affordable_factor(1, 1, 5.0, 33.3) == 1);
    }

    // Flips that keep coming late get two pictures for a while, then all again; on time, loading or at two already: as asked.
    {
        LateFlips on_time, late, loading, two;
        int least = 4, held = 0, after = 0;
        for (int i = 0; i < 1000; ++i) {
            least = std::min({least, on_time.limit(33.4, 4), loading.limit(i % 50 == 0 ? 900.0 : 33.4, 4)});
            if (two.limit(50.0, 2) != 2) least = 0;
        }
        MHF_CHECK(least == 4);
        for (int i = 0; i < 60; ++i) held = late.limit(i % 3 == 0 ? 50.0 : 33.4, 4);
        MHF_CHECK(held == 2);
        for (int i = 0; i < 400; ++i) after = late.limit(33.4, 4);
        MHF_CHECK(after == 4);
        LateFlips hitches; // a single long gap now and then (a zone loading) is no slow pace
        least = 4;
        for (int i = 0; i < 1000; ++i) least = std::min(least, hitches.limit(i % 50 == 10 ? 150.0 : 33.4, 4));
        MHF_CHECK(least == 4);
        LateFlips uneven;
        for (int i = 0; i < 60; ++i) held = uneven.limit(33.4, 4, i % 4 == 0);
        MHF_CHECK(held == 2);
    }

    // The scenery turns with the camera while a bigger crowd moves its own way and wins the camera's votes: the scenery is
    // drawn along its own arc, and the shadows (scene_motion) follow that arc, not the crowd's camera.
    {
        Replay replay;
        if (replay.enabled) {
            const auto turned = [](float degrees) {
                const float a = degrees * 3.14159265f / 180.0f, c = std::cos(a), s = std::sin(a);
                return std::array<float, 12>{c, 0, -s, 0, 1, 0, s, 0, c, 0, 0, 0};
            };
            const auto record = [&](float degrees, float crowd) {
                std::vector<RawTriangle> batch;
                for (std::uint32_t i = 0; i < 20; ++i) {
                    const bool scenery = i < 8;
                    MadeDraw d = scenery ? made_draw(0x1000u + i * 0x100u, -40.0f + 10.0f * static_cast<float>(i), -200.0f)
                                         : made_draw(0x9000u + i * 0x100u, crowd - 60.0f + 10.0f * static_cast<float>(i - 8u), -100.0f);
                    if (scenery) std::copy_n(turned(degrees).begin(), 12, d.info.view.begin());
                    replay.record_draw(d.info);
                    RawTriangle t = d.triangle;
                    t.draw = static_cast<std::uint32_t>(replay.recording.size() - 1);
                    replay.recording.back().world_sum = {t.v[0].world[0] + t.v[1].world[0] + t.v[2].world[0], 0.0f, 3.0f * d.info.world[11]};
                    replay.recording.back().world_points = 3;
                    for (int k = 0; k < (scenery ? 4 : 1); ++k) batch.push_back(t); // the biggest pieces are the scenery's
                }
                return batch;
            };
            const std::vector<RawTriangle> before = record(0.0f, 0.0f);
            replay.match(0);
            const std::vector<RawTriangle> now = record(20.0f, 6.0f);
            replay.match(0);
            MHF_CHECK(replay.ready);
            replay.prepare({BatchView{false, true, &now}}, {BatchView{false, true, &before}});
            Matrix at{}, whole{};
            replay.place_at(0.5f);
            MHF_CHECK(replay.scene_motion(0.5f, at, whole));
            // From the shown flip (20 degrees) back to halfway (10): turned by -10 about the eye.
            const std::array<float, 12> back = turned(-10.0f);
            float worst = 0.0f;
            const float p[3] = {1000.0f, 0.0f, -3000.0f};
            for (std::size_t k = 0; k < 3; ++k) {
                const float is = at[k] * p[0] + at[4 + k] * p[1] + at[8 + k] * p[2] + at[12 + k];
                const float should = back[k] * p[0] + back[3 + k] * p[1] + back[6 + k] * p[2];
                worst = std::max(worst, std::fabs(is - should));
            }
            std::printf("scenery's arc under another camera: shadows off by %.2f\n", static_cast<double>(worst));
            MHF_CHECK(worst < 1.0f);
        }
    }

    // FlatMap: what was put in is found, nothing else, over growing and clearing.
    {
        FlatMap<int> map;
        bool right = map.empty() && map.find(5) == nullptr;
        for (int round = 0; round < 3; ++round) {
            for (int k = 1; k <= 5000; ++k) map[static_cast<std::uint64_t>(k) << 20u] = k + round;
            right = right && map.size() == 5000;
            for (int k = 1; k <= 5000; ++k) {
                const int *v = map.find(static_cast<std::uint64_t>(k) << 20u);
                right = right && v != nullptr && *v == k + round && map.find((static_cast<std::uint64_t>(k) << 20u) + 1u) == nullptr;
            }
            if (round == 1) {
                map.clear();
                right = right && map.empty() && map.find(1u << 20u) == nullptr && map[7] == 0 && map.size() == 1;
                map.clear();
            }
        }
        MHF_CHECK(right);
    }

    // KeyCounts: counts per key, empty again after reset, over many rounds and a bigger table.
    {
        KeyCounts counts;
        bool right = true;
        for (std::uint64_t round = 0; round < 300; ++round) {
            const std::size_t keys = round % 2 == 0 ? 10 : 1000;
            counts.reset(keys);
            right = right && counts.count(round) == 0 && counts.count(0) == 0;
            for (std::uint64_t k = 0; k < keys; ++k) {
                for (std::uint64_t times = 0; times <= k % 3; ++times) right = right && counts.add(k * 7919 + round) == times;
            }
            for (std::uint64_t k = 0; k < keys; ++k) right = right && counts.count(k * 7919 + round) == k % 3 + 1;
        }
        MHF_CHECK(right);
    }

    // The task pool: every task runs exactly once, again and again, with more tasks than helpers too; in_shares covers
    // every item once.
    {
        TaskPool pool;
        bool once = true;
        for (int round = 0; round < 200; ++round) {
            const std::size_t count = 1 + static_cast<std::size_t>(round % 7);
            std::vector<std::atomic<int>> runs(count);
            run_tasks(pool, count, [&](std::size_t k) { runs[k].fetch_add(1); });
            for (auto &r : runs) once = once && r.load() == 1;
        }
        MHF_CHECK(once);
        std::vector<std::atomic<int>> items(10000);
        in_shares(pool, items.size(), 1, [&](std::size_t from, std::size_t to) {
            for (std::size_t i = from; i < to; ++i) items[i].fetch_add(1);
        });
        bool all = true;
        for (auto &i : items) all = all && i.load() == 1;
        MHF_CHECK(all);
    }

    return mhf::test::finish("psp_interpolation_replay");
}
