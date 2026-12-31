#pragma once

// Frame interpolation (docs/05-runtime-hle.md §6), the part both GPU renderers share: what a batch keeps of how it was
// drawn, placing its vertices again for an in-between picture (the first design: world positions through a camera
// between two flips; the second: frame_matching.hpp's draws moved with their transforms blended), pairing 2D between
// flips, which flips are interpolated at all, when each picture is due, and the MHF_INTERP_LOG report. Nothing here
// draws: each renderer keeps its batches (with its own draw state) and draws the vertices made here.

#include "frame_matching.hpp"
#include "frame_pacing_capture.hpp"
#include "helper_pool.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <mutex>
#include <map>
#include <condition_variable>
#include <functional>
#include <future>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

namespace mhf::psp::interpolation {

// A vertex as the renderers draw it: x, y in PSP pixels, z 0..65535, 1/w, texture coordinates, colors and fog.
struct ScreenVertex {
    float x, y, z, inv_w;
    float u, v;
    std::uint8_t color[4];
    std::uint8_t spec[4];
    float fog;
};
static_assert(sizeof(ScreenVertex) == 36);

[[nodiscard]] inline std::uint8_t to_byte(float v) { return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 255.0f) + 0.5f); }

// The camera a vertex was placed with: view and projection matrices, viewport and screen offset.
struct Camera {
    std::array<float, 12> view{};
    std::array<float, 16> proj{};
    std::array<float, 8> viewport{}; // x, y, z scale; x, y, z center; x, y offset
    bool operator==(const Camera &) const = default;
};
constexpr std::uint16_t kNoCamera = 0xFFFF;

// The index of `c` in `cameras` (`hint` first: usually the last one found), added when it is new; kNoCamera when the
// list is full.
[[nodiscard]] std::uint16_t camera_index(std::vector<Camera> &cameras, const Camera &c, std::uint16_t hint);

// Where a recorded vertex came from, to place it again for an in-between picture (frame interpolation): its point in
// the world (before the view matrix) and the camera. Sprite corners take x and y from different points.
struct Origin {
    float x_world[3]{}, y_world[3]{};
    std::uint64_t x_key{}, y_key{};  // the same point in another flip has the same key (0: no identity)
    std::uint16_t camera{kNoCamera}; // kNoCamera: drawn where it was recorded
    bool sprite{};
    // Where the same points were in the previous flip, when they were drawn then (filled in for the flip shown).
    bool x_moved{}, y_moved{};
    float x_before[3]{}, y_before[3]{};
};

// The identity of a vertex across flips: the drawing command (its use of the vertex address since the flip, which tells
// a repeated model apart) and the guest address the vertex was read from. V is gpu::Vertex.
template <class V> [[nodiscard]] std::uint64_t point_key(const V &v, std::uint32_t draw_use) {
    return v.source == 0 ? 0 : (static_cast<std::uint64_t>(draw_use) << 32u) | v.source;
}
template <class V>
[[nodiscard]] Origin origin_of(const V &x_from, const V &y_from, std::uint16_t camera, bool sprite, std::uint32_t draw_use) {
    Origin o;
    std::copy(x_from.world, x_from.world + 3, o.x_world);
    std::copy(y_from.world, y_from.world + 3, o.y_world);
    o.x_key = point_key(x_from, draw_use);
    o.y_key = point_key(y_from, draw_use);
    o.camera = camera;
    o.sprite = sprite;
    return o;
}

// A particle system reuses the memory of a particle that ended for a new one somewhere else, and the points are paired
// by that memory: moving them back drew the new particle on its way from the old one (fragments around the footsteps at
// 180 fps). A triangle of a reused particle jumps several times its own size in one flip, which the triangles of a layer
// such as the snow over the terrain never do (measured: none in a run through the village), although their points shift
// a little every flip and need their pairing. So in an effect, a piece (triangles joined by shared points) in which any
// fully paired triangle jumped more than twice its own size is drawn where this flip put it, through the interpolated
// camera, as a whole so that no shared point is torn apart. Everything else keeps its pairing.
void unpair_jumping_particles(std::vector<Origin> &origins);

// Interpolation v2: a 3D triangle as the GE had it before clipping, to be moved, clipped and placed again for each
// in-between picture: its points in the world (after the world matrix), what the vertices carry, and its draw.
struct RawVertex {
    float world[3];
    float u, v;
    std::uint8_t color[4], spec[4];
    float fog;
};
struct RawTriangle {
    RawVertex v[3];
    std::uint32_t draw; // index into the flip's draw summaries
};

// The raw triangle of three GE vertices (gpu::Vertex) of draw `draw`, whose summary learns where its geometry is
// (DrawSummary::world_sum, for telling apart instances that share a matrix), `scale` times as large
// (LiveSettings::world_scale). Flat shading takes the last vertex's color.
template <class V>
[[nodiscard]] RawTriangle raw_triangle(const V &a, const V &b, const V &c, bool flat, std::uint32_t draw, DrawSummary &summary, float scale = 1.0f) {
    RawTriangle t;
    t.draw = draw;
    const V *in[3] = {&a, &b, &c};
    for (int i = 0; i < 3; ++i) {
        const V &v = *in[i];
        const V &col = flat ? c : v; // flat shading: the last vertex's colour
        RawVertex &r = t.v[i];
        for (int k = 0; k < 3; ++k) r.world[k] = v.world[k] * scale;
        r.u = v.u;
        r.v = v.v;
        r.color[0] = to_byte(col.r); r.color[1] = to_byte(col.g); r.color[2] = to_byte(col.b); r.color[3] = to_byte(col.a);
        r.spec[0] = to_byte(col.sr); r.spec[1] = to_byte(col.sg); r.spec[2] = to_byte(col.sb); r.spec[3] = 0;
        r.fog = v.fog;
    }
    add_world_points(summary, t.v[0].world, t.v[1].world, t.v[2].world);
    return t;
}

// ---------------------------------------------------------------- 2D

// How far (PSP pixels) a vertex may move between two flips and still be taken as the same point: beyond that it is
// a cut, an object appearing, or a different thing drawn in the same place.
constexpr float kMaxMove = 32.0f;

// Texture coordinates travel with a point of the mesh, so two vertices that are the same point have the same ones
// (up to a small tolerance); when they differ the pairing is wrong, or the texture is animated.
constexpr float kMaxUvChange = 0.01f;

// Screen-space (2D) triangles move rigidly: a sprite slides, it does not stretch. Only such triangles, whose texture
// coordinates stayed the same too, are placed between their two positions.
constexpr float kMaxRigidSkew = 1.5f;

enum class Move { Still, Blend, Refuse };

[[nodiscard]] Move classify_triangle(const ScreenVertex *before, const ScreenVertex *now);

// `out` holds this flip's vertices; moves each triangle back toward `before` by (1 - t) when it slid rigidly.
void blend_vertices(const std::vector<ScreenVertex> &before, std::span<ScreenVertex> out, float t);

// Pairs the 2D batches of this flip with the previous flip's (looking ahead a few batches) and measures how much of the
// textured 2D content changed in a way an in-between picture cannot show: sprites that appeared, vanished or jumped.
// The previous picture is the base of every in-between picture, so such sprites would show twice for a moment (item
// icons of a list, text). Returns that count in sprites; `partner` gets, per batch of `now`, its pair or -1.
// Entry has `setup.through` and `vertices`; same(a, b) says two batches are the same on-screen thing, counted(e) whether
// a batch's sprites count (textured, not a clear).
template <class Entry, class Same, class Counted>
std::size_t analyze_2d(const std::vector<Entry> &now, const std::vector<Entry> &before, std::vector<int> &partner, const Same &same,
                       const Counted &counted) {
    partner.assign(now.size(), -1);
    std::vector<bool> used(before.size(), false);
    std::size_t next = 0, changed = 0;
    // Looking ahead counts the 2D batches only: the 3D before them (hundreds in a scene) would leave the 2D of the HUD
    // and the name tags without a partner.
    for (std::size_t i = 0; i < now.size(); ++i) {
        const Entry &e = now[i];
        if (!e.setup.through) continue;
        while (next < before.size() && !before[next].setup.through) ++next;
        std::size_t j = next;
        for (std::size_t look = 0; look < 4 && j < before.size(); ++j) {
            if (!before[j].setup.through) continue;
            if (same(e, before[j])) {
                partner[i] = static_cast<int>(j);
                used[j] = true;
                next = j + 1;
                break;
            }
            ++look;
        }
    }
    for (std::size_t i = 0; i < now.size(); ++i) {
        const Entry &e = now[i];
        if (!e.setup.through || !counted(e)) continue;
        if (partner[i] < 0) {
            changed += e.vertices.size() / 6;
            continue;
        }
        const Entry &b = before[static_cast<std::size_t>(partner[i])];
        std::size_t refused = 0;
        for (std::size_t v = 0; v + 2 < e.vertices.size(); v += 3) {
            refused += classify_triangle(&b.vertices[v], &e.vertices[v]) == Move::Refuse ? 1u : 0u;
        }
        changed += (refused + 1) / 2;
    }
    for (std::size_t j = 0; j < before.size(); ++j) {
        const Entry &b = before[j];
        if (!used[j] && b.setup.through && counted(b)) changed += b.vertices.size() / 6;
    }
    return changed;
}

// More changed sprites than this, in a flip that does not clear the screen, and the flip is shown as the game drew it
// (menus, item lists, dialogs over the previous picture). A flip that clears the colors first (every 3D scene, with
// its HUD) draws everything again over nothing, so the previous picture cannot show through and nothing is skipped.
constexpr std::size_t kMaxChangedSprites = 6;

// ---------------------------------------------------------------- the first design (world positions)

// The camera of the previous flip that `now` continues: same projection and viewport, and the nearest view matrix,
// which may only have turned a little (a cut is not interpolated).
[[nodiscard]] const Camera *continued_camera(const Camera &now, const std::vector<Camera> &before);
[[nodiscard]] Camera between(const Camera &a, const Camera &b, float t);
// World point to screen (x, y in PSP pixels, z 0..65535, 1/w), like the GE; false behind the near plane.
[[nodiscard]] bool project(const Camera &c, const float p[3], float out[4]);
// Places a point for an in-between picture: seen through the camera between the two flips and, when the same point
// was drawn in the previous flip (`was`), moved back toward where it was then (things that move on their own).
[[nodiscard]] bool place(const float world[3], const float *was, const Camera &camera, float t, float out[4]);
// Moves a recorded 3D batch to phase `t` between the previous flip and this one, with `cameras` the cameras at that
// phase. Each triangle is placed again as a whole, or left where it was drawn when one of its points cannot be (no
// camera, behind the camera).
void place_again(const std::vector<Origin> &origins, const std::vector<Camera> &cameras, std::span<ScreenVertex> vertices, float t);

// Where each point of this flip was in the previous one (objects that move on their own): the previous flip's points
// by key (open addressing, reused from flip to flip).
class PointHistory {
public:
    // Forgets everything and makes room for `points` points.
    void reset(std::size_t points);
    void add(const std::vector<Origin> &origins); // the previous flip's
    void recall(std::vector<Origin> &origins) const; // fills in x_moved/x_before, y_moved/y_before

private:
    struct PointSlot {
        std::uint64_t key{};
        const float *position{};
    };
    void insert(std::uint64_t key, const float *position);
    [[nodiscard]] const float *find(std::uint64_t key) const;
    [[nodiscard]] std::size_t slot_of(std::uint64_t key) const {
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 20u) & mask_;
    }
    std::vector<PointSlot> table_;
    std::size_t mask_{};
};

// How often each 64-bit key came up: a table kept from flip to flip (open addressing, nothing allocated once it is big
// enough), emptied by reset in constant time.
class KeyCounts {
public:
    void reset(std::size_t keys) {
        std::size_t capacity = 64;
        while (capacity < keys * 2) capacity <<= 1;
        if (capacity > slots_.size()) {
            slots_.assign(capacity, Slot{});
            round_ = 0;
        }
        mask_ = slots_.size() - 1;
        if (++round_ == 0) { // the rounds wrapped: forget the old marks
            for (Slot &slot : slots_) slot.round = 0;
            round_ = 1;
        }
    }
    // Counts `key` once more; returns how often it came before.
    std::uint32_t add(std::uint64_t key) {
        Slot &slot = find(key);
        if (slot.round != round_) slot = Slot{key, 0, round_};
        return slot.count++;
    }
    [[nodiscard]] std::uint32_t count(std::uint64_t key) const {
        const Slot &slot = const_cast<KeyCounts *>(this)->find(key);
        return slot.round == round_ ? slot.count : 0u;
    }

private:
    struct Slot {
        std::uint64_t key{};
        std::uint32_t count{};
        std::uint32_t round{};
    };
    Slot &find(std::uint64_t key) {
        std::size_t at = static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 32u) & mask_;
        while (slots_[at].round == round_ && slots_[at].key != key) at = (at + 1) & mask_;
        return slots_[at];
    }
    std::vector<Slot> slots_;
    std::size_t mask_{};
    std::uint32_t round_{};
};

// Runs task(0) .. task(count - 1) at once: task 0 on the calling thread, the others on the process's helpers
// (helper_pool.hpp) or the calling thread, whichever comes first. Returns when all are done.
void run_tasks(TaskPool &pool, std::size_t count, const std::function<void(std::size_t)> &task);

// Runs `work(from, to)` over [0, count) in pieces of at least `least` items: on the drawing thread alone when small,
// else with the helper threads (up to three for one player), each taking the next piece when done with one (a helper
// that starts late or a piece that costs more does not leave the others waiting).
template <typename Work> void in_shares(TaskPool &pool, std::size_t count, std::size_t least, const Work &work) {
    least = std::max<std::size_t>(1, least);
    const std::size_t lanes = std::max<std::size_t>(1, std::min(pool.lanes(), count / least));
    if (lanes <= 1) {
        work(0, count);
        return;
    }
    const std::size_t piece = std::max(least, count / (lanes * 8));
    std::atomic<std::size_t> next{0};
    run_tasks(pool, lanes, [&](std::size_t) {
        for (std::size_t from = next.fetch_add(piece); from < count; from = next.fetch_add(piece)) {
            work(from, std::min(count, from + piece));
        }
    });
}

// ---------------------------------------------------------------- the second design (frame_matching.hpp)

// What the second design reads of a batch: whether it is 2D, whether every primitive of it is among its raw triangles
// (no 3D sprite, no point without a world), and those triangles. For an effect that may fade (Replay::soften_changes):
// what makes less of it, and a number for its state, the same in two flips for batches one can be drawn with the other.
struct BatchView {
    enum class Fade : std::uint8_t { None, Alpha, Colour };
    bool through{};
    bool raw_complete{};
    const std::vector<RawTriangle> *raw{};
    Fade fade{Fade::None};
    std::uint64_t state{};
};
// The views of a renderer's batches (Entry has setup.through, raw_complete and raw).
template <class Entry> [[nodiscard]] std::vector<BatchView> views_of(const std::vector<Entry> &entries) {
    std::vector<BatchView> views;
    views.reserve(entries.size());
    for (const Entry &e : entries) views.push_back({e.setup.through, e.raw_complete, &e.raw});
    return views;
}
// The same, `look` (entry, view) telling each 3D batch's fade and state.
template <class Entry, class Look> [[nodiscard]] std::vector<BatchView> views_of(const std::vector<Entry> &entries, const Look &look) {
    std::vector<BatchView> views = views_of(entries);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (!views[i].through && views[i].raw_complete) look(entries[i], views[i]);
    }
    return views;
}

// The draws of the flip being recorded and of the ones before, how they match, and the 3D batches of the flip being
// shown made again for any moment between it and the one before.
class Replay {
public:
    // The second design is the default; MHF_INTERP_V1=1 goes back to placing the recorded points again for every batch.
    const bool enabled = std::getenv("MHF_INTERP_V1") == nullptr;

    float world_scale = 1.0f; // LiveSettings::world_scale: the draws and points kept are in centimetres

    // The space a triangle's corners have to land in for it to be drawn: the one the renderer gives the GE.
    gpu::GuardBand guard_band;

    // Recording: one summary and one viewport per drawing command since the flip.
    std::vector<DrawSummary> recording, summaries_before;
    std::vector<std::array<float, 8>> recording_viewports, viewports_now;
    void record_draw(const gpu::DrawInfo &draw) {
        // Commands with the state of the one before them (its matrices and texture) move as one: they are one draw here,
        // known by its first command. A map is thousands of commands of a few points each in a few hundred such draws.
        if (draw.same_state && !recording.empty()) {
            ++recording.back().commands;
            return;
        }
        recording.push_back(summarize(draw));
        if (world_scale != 1.0f) rescale(recording.back(), world_scale);
        recording_viewports.push_back(draw.viewport);
    }

    // At a flip into `shown`: matches its draws with the previous flip's and decides whether the two may be blended
    // (ready). With MHF_INTERP_V2_LOG=1, reports once a second how the matching went: draws, matched, repaired
    // instances, rejected pairs, the camera's turn and move, and the cuts.
    void match(std::uint32_t shown);
    // match() in two parts: the first takes the flip's draws (recording starts anew), the second pairs them with the
    // previous flip's and may run on another thread while the next flip is recorded (it reads only summaries_before
    // and older, which recording leaves alone).
    void match_begin(std::uint32_t shown);
    void match_end();
    // The helper threads this replay's work is shared with (the renderer's other parallel work uses them too).
    [[nodiscard]] TaskPool &tasks() { return tasks_; }

    Matcher matcher;
    CutThresholds cut_thresholds = [] {
        CutThresholds t;
        t.diagnose = std::getenv("MHF_INTERP_V2_LOG") != nullptr; // the log tells whether the camera follows the crowd
        return t;
    }();
    std::vector<DrawSummary> older;        // the previous flip's draws (summaries_before is the shown flip's)
    std::vector<std::int32_t> older_of;    // per draw of the shown flip: its partner in `older`, or -1
    RigidMotion camera_motion;
    bool ready = false; // the flip being shown matched the one before, without a cut

    // What of each draw's transform does not depend on the moment, worked out once a flip (prepare): a point in
    // the world goes back to the model (back), then to eye space at the moment (blended from older_eye to own, kept
    // at own, or following the camera), then through the projection. Fixed draws keep the transform they were drawn
    // with.
    struct Draw {
        enum Kind : std::uint8_t { kFixed, kStill, kBlend, kFollow } kind = kFixed;
        Matrix fixed, older_eye, own, back, projection_old, projection_new;
        // An animated (skinned) draw whose partner drew as many triangles: each point is blended between where it was
        // in the model then (back_old) and now, its triangles found again by their order in the draw.
        bool deform = false;
        std::size_t old_first = 0, new_first = 0;
        Matrix back_old;
        // Its points in the model now and then (back, back_old), the same at every moment so worked out once a flip:
        // `deform_count` triangles from triangle `deform_at` of deform_points_.
        std::size_t deform_at = 0, deform_count = 0;
        // A pair whose eye transform moved rigidly (scenery that stood still while the camera moved, or a piece that
        // moved as one): it follows its own motion's arc, so a wrong camera vote cannot pull it off its path.
        bool rigid = false;
        RigidMotion motion;
    };
    // A share of a batch's triangles, placed by one thread into its own vertices.
    struct Chunk {
        std::size_t batch, from, to;
        bool leaving = false; // of leaving_tris_, drawn with the batch
    };
    bool prepared = false;
    std::vector<Draw> draws; // the first draw of each group (group_of_) holds its group's
    std::vector<std::uint32_t> needed; // the draws the shown picture's 3D batches come from
    std::vector<Chunk> chunks;
    std::vector<std::size_t> first_chunk; // per batch
    // The vertices a chunk placed at the last place_at (its first `chunk_count` of the room kept for it in chunk_out).
    [[nodiscard]] std::span<const ScreenVertex> placed(std::size_t chunk) const {
        return {chunk_out[chunk].data(), chunk_count[chunk]};
    }
    // Effects without a partner fade in, and the flip before's fade out (soften_changes); MHF_SOFT_PAIRS=0: they appear and
    // vanish at the flip, for comparing.
    bool soft_pairs = [] {
        const char *set = std::getenv("MHF_SOFT_PAIRS");
        return set == nullptr || set[0] != '0';
    }();
    // A figure's light goes from one flip's to the next's as evenly as the figure moves; MHF_LIT_PAIRS=0: it steps at the flip, for comparing.
    bool lit_pairs = [] {
        const char *set = std::getenv("MHF_LIT_PAIRS");
        return set == nullptr || set[0] != '0';
    }();
    [[nodiscard]] bool softened() const noexcept { return softened_; }
    // Whether an effect moves, or fades, over this flip: it then covers something else in each picture (the shadows' mask).
    [[nodiscard]] bool effects_change() const noexcept { return effects_change_; }
    // Per draw of either flip where its triangles start and how many there are.
    std::vector<std::size_t> old_first, old_count, new_first, new_count;

    // Once a flip, before the first picture: `now` are the shown flip's batches, `before` the previous flip's. The
    // vectors the views point into must stay until the next match().
    void prepare(const std::vector<BatchView> &now, const std::vector<BatchView> &before);
    // The shown flip's 3D batches at moment `t` (0 the previous flip, 1 this one), per chunk (placed).
    // Returns the camera's motion up to that moment.
    Matrix place_at(float t);
    // How the scenery itself moved, for projected shadows (shadow_planner.hpp), which must follow the ground as it is
    // drawn at moment `t`: from the shown flip to `t` (at) and over the whole flip, from the one before (whole). The
    // camera found by the votes of all the draws can differ from that (monsters or plants outvote it in places), so the
    // biggest pieces vote, by their triangles: not skinned, not in the game's effects' layers. False: none voted.
    // After place_at(t). The OpenGL renderer has the same votes in its own replay (gl_backend.cpp, render_between).
    // `projection`, when given: the projection the scenery is drawn with at `t` (a camera that zooms changes it from
    // flip to flip, and the in-between pictures blend it), for the shadows to find each pixel's point with.
    bool scene_motion(float t, Matrix &at, Matrix &whole, Matrix *projection = nullptr) const;
    // Its biggest pieces, the same for all the pictures of a flip: found at the first (prepare() empties them).
    mutable std::vector<std::uint32_t> scene_voters_;
    mutable bool scene_voters_found_{};


private:
    TaskPool tasks_;
    mutable gpu::LeftOut left_out_{"pictures between"};
    // What match() counts for its log (MHF_INTERP_V2_LOG), this replay's own.
    struct MatchTotals {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        unsigned flips = 0, cuts = 0, continued = 0, off_crowd = 0;
        std::uint64_t crowd_votes = 0, camera_crowd_votes = 0, crowd_voters = 0;
        std::uint64_t eligible = 0, matched = 0, repaired = 0, rejected = 0, crowded = 0, objects = 0, votes = 0, voters = 0;
        float sum_angle = 0;
        float max_angle = 0, max_distance = 0, max_rejected = 0, max_own = 0;
        double us = 0;
        std::map<std::string, unsigned> why;
    };
    MatchTotals totals_;
    // MHF_INTERP_V2_LOG: the skinned draws prepared (monsters, hunters, characters) and how they move between flips:
    // no partner in the flip before, a partner with another count of points, a partner refused point for point
    // (instances), deformed (blended point for point).
    std::atomic<std::uint64_t> skinned_[4]{};
    // MHF_JUDDER_LOG: how evenly each moving draw travels from the flip before to the shown one over the pictures
    // between (judder: a piece that stands still and then jumps), per way it is blended, and the meshes judder most.
    struct Judder {
        double px[8]{};            // the jumps' size beyond an even step, in PSP pixels, per way (judder_way)
        std::uint64_t moving[8]{}; // draws moving over a pixel a flip, per way
        std::uint64_t jumping[8]{}; // of those, the ones whose largest step is over twice an even one
        std::uint64_t stepped = 0, still_then_moving = 0; // unique meshes standing still for a flip, then moving
        std::unordered_map<std::uint64_t, std::pair<double, std::uint32_t>> worst; // key: jump px, way
        std::unordered_map<std::uint64_t, float> last_move; // key: the last flip's move (unique meshes)
        unsigned flips = 0;
        std::uint64_t lone_same_key = 0, lone_new_key = 0, lone_rejected = 0; // skinned draws without a partner
        std::string lone_example;
        float top_jump = 0.0f; // the largest jump this second, and how it went
        std::string top;
    };
    Judder judder_;
    void measure_judder();
public:
    // The number of the flip's first picture between (as MHF_VK_DUMP names it), set before it is prepared: suspects
    // are logged with it, to find them in a dump.
    std::uint64_t flip_label = 0;
    // MHF_SUSPECTS: the label of the last flip found suspect (find_suspects), for the dump to take its pictures.
    std::atomic<std::uint64_t> suspect_label{0};
private:
    struct Suspect {
        std::uint64_t key;
        int way;
        bool skinned;
        std::uint32_t instances;
        float move, jump, from[3], to[3], size[3]; // size: the box around its points, largest first
    };
    std::vector<Suspect> suspects_;
    void find_suspects();
    // A group's transform (world point to clip space) at moment `t` and its eye-to-clip part (for deforming draws).
    void transform_group(std::size_t k, const Matrix &camera_t, float t, Matrix &transform, Matrix &view_t) const;
    bool had_before_ = false; // match_begin found a flip before the one shown
    void prepare_draw(std::uint32_t n);
    void deform_points(Draw &d, std::uint32_t n);
    void turn_about(Draw &out, const DrawSummary &now, const DrawSummary &then, std::size_t count) const;
    // How far a skinned draw's points moved in the model between the two flips, and the box they fill now.
    struct PointsMoved {
        bool known = false;
        float lo[3]{1e30f, 1e30f, 1e30f}, hi[3]{-1e30f, -1e30f, -1e30f};
        float moved = 0.0f; // the largest move, squared
        void add(const PointsMoved &other) noexcept;
        [[nodiscard]] bool same_model() const noexcept;
    };
    [[nodiscard]] PointsMoved points_moved(const Draw &d, std::size_t count) const;
    [[nodiscard]] bool shared_mesh(const DrawSummary &d) const; // drawn more than once in one of the flips
    // The shown flip's skinned draws of shared meshes, each with its partner; and which are the same model as it.
    struct Piece {
        std::uint32_t now = 0, then = 0;
        PointsMoved moved;
    };
    std::vector<Piece> pieces_;
    std::vector<std::uint8_t> same_model_;
    std::vector<std::uint32_t> body_[2]; // per draw of either flip, the animal it is a piece of
    void find_same_models();
    // The largest move of a point between the newer draw `d` (its points now, through d.back) and the older draw
    // `older_index` (its points then, through its own matrices), squared; < 0: they cannot be compared.
    [[nodiscard]] float largest_move(const Draw &d, std::size_t count, std::size_t older_index) const;
    [[nodiscard]] float largest_move(const Matrix &back_now, std::size_t new_at, std::size_t count, std::size_t older_index) const;
    // Whether the older partner of `d` is clearly the nearest of the older draws of its mesh (a fast motion moves a
    // small piece more than its own size from flip to flip; another instance, a herd's, is then still farther).
    [[nodiscard]] bool nearest_instance(const Draw &d, std::size_t count, std::size_t partner, std::uint64_t key) const;
    // The older skinned draws of each mesh drawn more than once (instances), for nearest_instance.
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> older_instances_, newer_instances_;
    // Instances of a skinned mesh drawn two to four times in both flips (a pair of fists, Rajang's mirrored manes):
    // each is paired with an older one so that all together they move the least (the matching, and the drawing order,
    // can swap the two sides of a model: each piece then blends across the picture, a ghost for the pictures between),
    // and blended point by point (assigned_).
    void assign_instances();
    std::vector<std::uint8_t> assigned_;
    // Writes at most six vertices a triangle (one clipped into a quad) to `out`; returns how many. `fixed` tells
    // whether every draw of those triangles kept its transform (Draw::kFixed): then they are the same at every moment.
    [[nodiscard]] RawTriangle fade(const RawTriangle &tri, std::size_t ordinal, BatchView::Fade by) const;
    // Effects drawn in one of the two flips only (a new cloud, one that ended) would appear and vanish
    // whole at the flip: they fade in over the pictures between, and out, each following the camera only. Not a pair refused,
    // nor one drawn anew in the other's place and size: two half-faded clouds cover less than one, and it would pulse at
    // every flip. Nor what is faint as the game draws it. The flip before's are drawn with a batch of the same state: find_leaving gives each its batch, before the
    // chunks are cut; soften_changes prepares both kinds once the draws are.
    void find_leaving(const std::vector<BatchView> &now, const std::vector<BatchView> &before);
    void soften_changes();
    void log_changes(const std::vector<BatchView> &now) const; // MHF_EFFECT_LOG
    struct Leaving {
        std::size_t batch;   // of the shown flip, drawn with it
        std::uint32_t older; // the draw
        std::size_t first, count; // its triangles in leaving_tris_
    };
    std::vector<Leaving> leaving_;
    std::vector<RawTriangle> leaving_tris_; // copies; their draws are numbered on from the shown flip's
    std::vector<std::uint8_t> older_taken_;  // per draw of the flip before: it has a partner
    std::vector<std::int32_t> old_batch_;    // per draw of the flip before: the batch it is in, -1 in several
    std::vector<std::uint8_t> new_fades_;    // per draw of the shown flip: its batch may fade
    struct Fresh {
        std::uint32_t draw;
        std::size_t batch;
        bool steady; // shown as the flip drew it
    };
    std::vector<Fresh> fresh_; // the shown flip's effects without a partner
    std::size_t replaced_ = 0;
    std::vector<std::uint8_t> refused_new_, new_replaces_; // per draw of the shown flip
    std::vector<std::array<float, 8>> older_viewports_;
    std::vector<Matching::Refused> refused_;
    std::uint32_t followed_ = 0; // MHF_EFFECT_LOG (Matching::followed)
    float followed_motion_ = 0.0f, effect_turn_ = 0.0f;
    std::uint32_t reordered_ = 0;
    std::size_t no_batch_ = 0, over_limit_ = 0; // leaving effects no batch could take, and past the limit
    bool softened_ = false, effects_change_ = false;
    std::size_t place_batch(std::size_t batch, const BatchView &entry, std::size_t from, std::size_t to, ScreenVertex *out,
                            bool &fixed) const;

    // Per chunk, room for the most its triangles can make, kept from picture to picture (writing a picture's vertices
    // in place instead of growing a vector), and how many the last picture made.
    std::vector<std::vector<ScreenVertex>> chunk_out;
    std::vector<std::size_t> chunk_count;
    // Per chunk: placed since prepare, from draws that are all fixed, so the next pictures of the flip keep its vertices.
    std::vector<std::uint8_t> chunk_fixed_;

    std::vector<BatchView> now_;
    // Each needed draw's motion in eye space (newer times older's inverse), as a key, and how many objects moved alike:
    // scenery that stood still all moved as the camera did, a monster or a hunter moved its own way.
    std::vector<std::uint64_t> motion_key_;
    // How many eligible draws of each key in each flip, how many objects shared each motion, and the objects counted.
    KeyCounts newer_key_draws_, older_key_draws_, motion_count_, motion_objects_;
    // Draws that share everything their transform is made of (the pieces of one object, the terrain's many draws under
    // one matrix) form a group, prepared once a flip and moved once a picture: per draw its group, per group its first
    // draw and the hash of its matrices, and the groups by that hash (open addressing, group + 1, 0 empty). A skinned
    // draw is a group of its own (its points are blended draw by draw).
    std::vector<std::uint32_t> group_of_, group_draw_;
    std::vector<std::uint64_t> group_hash_;
    std::vector<std::uint32_t> group_table_;
    [[nodiscard]] const DrawSummary *older_partner(std::uint32_t n) const;
    [[nodiscard]] bool same_transform(std::uint32_t a, std::uint32_t b) const;
    void group_draws();
    std::vector<Matrix> transforms_; // per group: world point to clip space at the picture's moment
    // The triangles of the previous flip in drawing order; per batch of this flip, the order of its first triangle.
    // Per draw of the shown flip, then per leaving one: its colours go from its partner's to its own, it fades in, or out (fade).
    enum : std::uint8_t { kSteady, kPairFades, kFadesIn, kFadesOut };
    std::vector<std::uint8_t> fades_;
    std::vector<const RawTriangle *> old_tris_;
    std::vector<const RawTriangle *> new_tris_; // the shown flip's 3D triangles in the same order as new_first counts
    std::vector<std::size_t> batch_ordinal_;
    std::vector<std::uint8_t> wanted_; // per draw of the shown flip: whether a complete 3D batch of it is placed again
    std::vector<Matrix> view_t_; // per group of a deforming draw: eye space to clip space at the moment
    // Per triangle of a deforming draw, its three points in the model now and then (Draw::deform_at), and per skinned
    // draw needed where its triangles start there.
    struct DeformTriangle {
        float now[3][4], then[3][4]; // x, y, z and one unused, read four at a time
    };
    std::vector<DeformTriangle> deform_points_;
    std::vector<std::size_t> deform_at_;
    float t_ = 1.0f;
};

// ---------------------------------------------------------------- pacing

// A flip that comes faster than this (ms) after the one before is not interpolated (the game is not at 30 fps), nor
// one after a stall longer than kStallMs.
constexpr double kTooFastMs = 22.0;
constexpr double kStallMs = 150.0;

// Whether a flip is interpolated (PacingEvent::Scheduled) or why not: no previous picture to start from, the shown
// target was copied into or sampled while drawn, the pace, nothing recorded, or (menus(), asked last) 2D that changed
// too much in a flip that does not clear the screen.
template <class Menus>
[[nodiscard]] PacingEvent classify_flip(bool previous_valid, bool copied_or_self_sampled, double ms, bool nothing_recorded,
                                        const Menus &menus) {
    if (!previous_valid) return PacingEvent::NoPrevious;
    if (copied_or_self_sampled) return PacingEvent::CopyOrSelfSample;
    if (ms < kTooFastMs || ms > kStallMs) return ms < kTooFastMs ? PacingEvent::TooFast : PacingEvent::LongGap;
    if (nothing_recorded) return PacingEvent::EmptyTape;
    if (menus()) return PacingEvent::ChangedSprites; // lists, menus and dialogs: sprites appear, vanish or jump
    return PacingEvent::Scheduled;
}

// The in-between pictures of a flip in time: the flip arrived at `start`, `interval` after the one before, and each
// picture is `step` (interval / k) after the one before.
struct Pacing {
    bool active{};
    bool anchored{}; // the flip's first picture was drawn (anchor)
    std::chrono::steady_clock::time_point start{}, next_due{};
    std::chrono::steady_clock::duration interval{}, step{};

    void begin(std::chrono::steady_clock::time_point now, std::chrono::steady_clock::duration flip_interval, int factor) {
        active = true;
        anchored = false;
        start = now;
        interval = flip_interval;
        step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(flip_interval / factor);
        next_due = now; // the first in-between picture goes out at once
    }
    // Before the flip's first picture, drawn at `now`: when it comes late (the drawing thread waited for the flip's
    // matching, or ran a display list), the flip's slots move with it, by up to three quarters of a step, so they stay
    // evenly spaced and none is lost; the flip's own picture still comes before the next flip. Later calls do nothing.
    void anchor(std::chrono::steady_clock::time_point now);
    // Where the shown picture is between the previous flip (0) and this one (1) at `when`. Pictures run one step behind
    // the game: the first one, drawn as the flip arrives, is already one step in, and the flip's own picture is due one
    // step before the next flip is.
    [[nodiscard]] float phase_at(std::chrono::steady_clock::time_point when) const;
    // After a picture made at `now`: the next one at the next slot (anchored to the flip, so waking up a little late does
    // not add up), at once if that slot has already passed, and never after the moment the flip's own picture is due.
    void schedule_next(std::chrono::steady_clock::time_point now);
};

// How many pictures a flip can afford: the target's factor, or a divisor of it (so the pictures stay even on a display
// at the target rate: 120 -> 60 -> 30), such that the in-between pictures take at most `budget` of the flip's interval
// on the drawing thread, which also runs the game's display lists: in-between pictures must never slow the game.
// `cost_ms` is what one in-between picture recently took. Going up again needs a fifth of headroom, so the rate does
// not flap at the edge.
[[nodiscard]] int affordable_factor(int factor, int current, double cost_ms, double interval_ms, double budget = 0.5);

// The game's pace before the in-between pictures: what affordable_factor() works out knows the drawing thread alone, and the
// game waits for its display lists and works before the next, so pictures it found room for could still make one flip in
// three a vertical blank late (the village with the shadows: 24 flips a second for 30). When flips keep coming late, half
// the pictures go for a while, longer each time they come back too early. Never fewer than two: a scene the game itself
// draws slower than 30 a second gains nothing from fewer.
class LateFlips {
public:
    // At each flip: the gap since the last one (its measured length), the pictures it would get, and whether the last one's
    // were all made (fewer than planned come unevenly: two of four showed three quarters and all of the way). Returns those
    // it gets.
    int limit(double gap_ms, int factor, bool all_made = true) {
        return limit(gap_ms, factor, all_made, [] { return false; });
    }
    // `instead`: asked before the pictures go; true: something else gave way (the shadows' size, ShadowLoad), they stay.
    template <class F> int limit(double gap_ms, int factor, bool all_made, F instead) {
        if (!late(gap_ms, factor, all_made)) return resting_ ? std::min(factor, 2) : factor;
        if (instead()) {
            give_back();
            return factor;
        }
        return hold(factor);
    }
    // Something else gave way: all the pictures again, and the pace from now on.
    void give_back() {
        gap_ = short_ = 0.0;
        hold_ = calm_ = 0;
    }
    [[nodiscard]] bool holding() const { return hold_ > 0; }

private:
    bool late(double gap_ms, int factor, bool all_made);
    int hold(int factor);

    bool resting_{};      // this flip still has fewer
    double gap_{};        // the gap between flips, a running average (0: none yet)
    double short_{};      // the share of flips whose pictures were not all made, a running average
    int hold_{};          // flips left with fewer pictures
    int next_hold_{150};  // how long the next time
    int calm_{};          // flips since the pictures came back
};

// What an in-between picture costs the drawing thread (MHF_INTERP_LOG=1): calculating the vertices, uploading them,
// setting the state of each batch, and the draw calls.
struct PictureCost {
    std::uint64_t pictures{}, batches{}, vertices{}, shows{};
    double calc_us{}, upload_us{}, state_us{}, draw_us{};
    double replay_us{}; // of calc_us: the second design making the 3D again (where a renderer measures it apart)
    double show_us{}, swap_us{}; // putting a picture on the window, and the buffer swap inside it (waits for the GPU)
};

// MHF_INTERP_LOG=1: every 120 flips, how often each case happened, the pictures put on screen per second (`shown`
// pictures so far) and what a picture costs (then reset).
class InterpolationLog {
public:
    void flip(int factor, const FramePacingTotals &totals, std::uint64_t shown, std::chrono::steady_clock::time_point now,
              PictureCost &cost);

private:
    const bool on_ = std::getenv("MHF_INTERP_LOG") != nullptr;
    std::uint64_t shown_{};                              // pictures shown at the last log line
    std::chrono::steady_clock::time_point time_{};       // and when
};

} // namespace mhf::psp::interpolation
