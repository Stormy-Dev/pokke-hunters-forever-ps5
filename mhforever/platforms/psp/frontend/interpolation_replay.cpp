// Frame interpolation shared by the renderers (interpolation_replay.hpp). Moved out of the OpenGL renderer as it was.

#include "interpolation_replay.hpp"

#include "lanes4.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstddef>
#include <cstring>
#include <map>
#include <string>
#include <condition_variable>
#include <mutex>
#include <unordered_map>

namespace mhf::psp::interpolation {

std::uint16_t camera_index(std::vector<Camera> &cameras, const Camera &c, std::uint16_t hint) {
    if (hint < cameras.size() && cameras[hint] == c) return hint;
    for (std::size_t i = 0; i < cameras.size(); ++i) {
        if (cameras[i] == c) return static_cast<std::uint16_t>(i);
    }
    if (cameras.size() >= kNoCamera) return kNoCamera;
    cameras.push_back(c);
    return static_cast<std::uint16_t>(cameras.size() - 1);
}

void unpair_jumping_particles(std::vector<Origin> &origins) {
    for (const Origin &o : origins) {
        if (o.sprite) return; // triangles only (sprites take x and y from different points)
    }
    const std::size_t count = origins.size() / 3;
    if (count == 0) return;
    const auto distance = [](const float *a, const float *b) {
        const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    // Triangles that jumped.
    std::vector<bool> jumped(count, false);
    bool any = false;
    for (std::size_t t = 0; t < count; ++t) {
        const Origin *p = &origins[t * 3];
        if (!p[0].x_moved || !p[1].x_moved || !p[2].x_moved) continue;
        const float size = std::max({distance(p[0].x_world, p[1].x_world), distance(p[1].x_world, p[2].x_world),
                                     distance(p[0].x_world, p[2].x_world)});
        const float jump = std::max({distance(p[0].x_world, p[0].x_before), distance(p[1].x_world, p[1].x_before),
                                     distance(p[2].x_world, p[2].x_before)});
        jumped[t] = jump > 2.0f * size;
        any = any || jumped[t];
    }
    if (!any) return;
    // Pieces: triangles that share a point (the same key) are joined.
    std::vector<std::size_t> parent(count);
    for (std::size_t i = 0; i < count; ++i) parent[i] = i;
    const auto root = [&](std::size_t i) {
        while (parent[i] != i) i = parent[i] = parent[parent[i]];
        return i;
    };
    std::unordered_map<std::uint64_t, std::size_t> owner;
    owner.reserve(origins.size());
    for (std::size_t i = 0; i < origins.size(); ++i) {
        if (origins[i].x_key == 0) continue;
        const auto [it, fresh] = owner.emplace(origins[i].x_key, i / 3);
        if (!fresh) parent[root(i / 3)] = root(it->second);
    }
    std::vector<bool> piece_jumped(count, false);
    for (std::size_t t = 0; t < count; ++t) {
        if (jumped[t]) piece_jumped[root(t)] = true;
    }
    for (std::size_t t = 0; t < count; ++t) {
        if (!piece_jumped[root(t)]) continue;
        for (std::size_t a = t * 3; a < t * 3 + 3; ++a) origins[a].x_moved = origins[a].y_moved = false;
    }
}

namespace {

bool nearly_equal(float a, float b) { return std::fabs(a - b) <= 1e-3f * std::max(1.0f, std::fabs(a)); }

} // namespace

Move classify_triangle(const ScreenVertex *before, const ScreenVertex *now) {
    float dx[3], dy[3];
    bool still = true;
    for (int k = 0; k < 3; ++k) {
        dx[k] = now[k].x - before[k].x;
        dy[k] = now[k].y - before[k].y;
        if (std::fabs(now[k].u - before[k].u) > kMaxUvChange || std::fabs(now[k].v - before[k].v) > kMaxUvChange) {
            return Move::Refuse;
        }
        if (std::fabs(dx[k]) > kMaxMove || std::fabs(dy[k]) > kMaxMove) return Move::Refuse;
        still = still && std::fabs(dx[k]) < 0.01f && std::fabs(dy[k]) < 0.01f;
    }
    if (still) return Move::Still;
    for (int k = 1; k < 3; ++k) {
        if (std::fabs(dx[k] - dx[0]) > kMaxRigidSkew || std::fabs(dy[k] - dy[0]) > kMaxRigidSkew) return Move::Refuse;
    }
    return Move::Blend;
}

// `out` holds this flip's vertices; moves each triangle back toward `before` by (1 - t) when it slid rigidly.
void blend_vertices(const std::vector<ScreenVertex> &before, std::span<ScreenVertex> out, float t) {
    for (std::size_t i = 0; i + 2 < out.size(); i += 3) {
        if (classify_triangle(&before[i], &out[i]) != Move::Blend) continue;
        for (std::size_t k = 0; k < 3; ++k) {
            out[i + k].x = before[i + k].x + (out[i + k].x - before[i + k].x) * t;
            out[i + k].y = before[i + k].y + (out[i + k].y - before[i + k].y) * t;
        }
    }
}

// The camera of the previous flip that `now` continues: same projection and viewport, and the nearest view matrix,
// which may only have turned a little (a cut is not interpolated).
const Camera *continued_camera(const Camera &now, const std::vector<Camera> &before) {
    const Camera *best = nullptr;
    float best_distance = 0;
    for (const Camera &c : before) {
        bool same_lens = true;
        for (std::size_t i = 0; i < c.proj.size() && same_lens; ++i) same_lens = nearly_equal(now.proj[i], c.proj[i]);
        for (std::size_t i = 0; i < c.viewport.size() && same_lens; ++i) same_lens = nearly_equal(now.viewport[i], c.viewport[i]);
        if (!same_lens) continue;
        float turn = 0, distance = 0;
        for (std::size_t i = 0; i < 12; ++i) {
            const float d = std::fabs(now.view[i] - c.view[i]);
            if (i < 9) turn += d;
            distance += d;
        }
        if (turn > 0.75f) continue;
        if (best == nullptr || distance < best_distance) {
            best = &c;
            best_distance = distance;
        }
    }
    return best;
}

Camera between(const Camera &a, const Camera &b, float t) {
    Camera c = b;
    for (std::size_t i = 0; i < c.view.size(); ++i) c.view[i] = a.view[i] + (b.view[i] - a.view[i]) * t;
    for (std::size_t i = 0; i < c.proj.size(); ++i) c.proj[i] = a.proj[i] + (b.proj[i] - a.proj[i]) * t;
    return c;
}

// World point to screen (x, y in PSP pixels, z 0..65535, 1/w), like the GE; false behind the near plane.
bool project(const Camera &c, const float p[3], float out[4]) {
    float view[3];
    for (std::size_t i = 0; i < 3; ++i) {
        view[i] = p[0] * c.view[i] + p[1] * c.view[3 + i] + p[2] * c.view[6 + i] + c.view[9 + i];
    }
    float clip[4];
    for (std::size_t i = 0; i < 4; ++i) {
        clip[i] = view[0] * c.proj[i] + view[1] * c.proj[4 + i] + view[2] * c.proj[8 + i] + c.proj[12 + i];
    }
    if (!(clip[3] > 0.0f) || !(clip[2] > -clip[3])) return false;
    const float inv_w = 1.0f / clip[3];
    out[0] = clip[0] * inv_w * c.viewport[0] + c.viewport[3] - c.viewport[6];
    out[1] = clip[1] * inv_w * c.viewport[1] + c.viewport[4] - c.viewport[7];
    out[2] = clip[2] * inv_w * c.viewport[2] + c.viewport[5];
    out[3] = inv_w;
    return std::isfinite(out[0]) && std::isfinite(out[1]);
}

// Places a point for an in-between picture: seen through the camera between the two flips and, when the same point
// was drawn in the previous flip (`was`), moved back toward where it was then (things that move on their own).
bool place(const float world[3], const float *was, const Camera &camera, float t, float out[4]) {
    if (!project(camera, world, out)) return false;
    if (was == nullptr) return true;
    const float moved[3] = {was[0] + (world[0] - was[0]) * t, was[1] + (world[1] - was[1]) * t,
                            was[2] + (world[2] - was[2]) * t};
    // A point that seems to have jumped far is another thing drawn from the same data: keep it where it is now.
    float s[4];
    if (project(camera, moved, s) && std::fabs(s[0] - out[0]) <= kMaxMove && std::fabs(s[1] - out[1]) <= kMaxMove) {
        std::copy(s, s + 4, out);
    }
    return true;
}

void place_again(const std::vector<Origin> &origins, const std::vector<Camera> &cameras, std::span<ScreenVertex> vertices, float t) {
    if (origins.size() != vertices.size()) return;
    for (std::size_t i = 0; i + 2 < vertices.size(); i += 3) {
        ScreenVertex placed[3];
        bool ok = true;
        for (std::size_t k = 0; k < 3 && ok; ++k) {
            const Origin &o = origins[i + k];
            placed[k] = vertices[i + k];
            if (o.camera >= cameras.size()) { // also kNoCamera
                ok = false;
                break;
            }
            const Camera &camera = cameras[o.camera];
            float sx[4];
            ok = place(o.x_world, o.x_moved ? o.x_before : nullptr, camera, t, sx);
            if (!ok) break;
            placed[k].x = sx[0];
            if (o.sprite) {
                float sy[4];
                ok = place(o.y_world, o.y_moved ? o.y_before : nullptr, camera, t, sy);
                placed[k].y = sy[1];
            } else {
                placed[k].y = sx[1];
                placed[k].z = sx[2];
                placed[k].inv_w = sx[3];
            }
        }
        if (ok) std::copy(placed, placed + 3, vertices.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

void PointHistory::reset(std::size_t points) {
    std::size_t capacity = 1024;
    while (capacity < points * 2) capacity <<= 1;
    table_.assign(capacity, PointSlot{});
    mask_ = capacity - 1;
}

void PointHistory::insert(std::uint64_t key, const float *position) {
    for (std::size_t i = slot_of(key);; i = (i + 1) & mask_) {
        if (table_[i].key == 0) {
            table_[i] = PointSlot{key, position};
            return;
        }
        if (table_[i].key == key) return;
    }
}

const float *PointHistory::find(std::uint64_t key) const {
    for (std::size_t i = slot_of(key);; i = (i + 1) & mask_) {
        if (table_[i].key == key) return table_[i].position;
        if (table_[i].key == 0) return nullptr;
    }
}

void PointHistory::add(const std::vector<Origin> &origins) {
    for (const Origin &o : origins) {
        if (o.x_key != 0) insert(o.x_key, o.x_world);
        if (o.y_key != 0 && o.y_key != o.x_key) insert(o.y_key, o.y_world);
    }
}

void PointHistory::recall(std::vector<Origin> &origins) const {
    for (Origin &o : origins) {
        if (o.x_key != 0) {
            const float *was = find(o.x_key);
            o.x_moved = was != nullptr;
            if (o.x_moved) std::copy(was, was + 3, o.x_before);
        }
        if (o.y_key != 0) {
            const float *was = find(o.y_key);
            o.y_moved = was != nullptr;
            if (o.y_moved) std::copy(was, was + 3, o.y_before);
        }
    }
}



void run_tasks(TaskPool &pool, std::size_t count, const std::function<void(std::size_t)> &task) {
    if (count == 0) return;
    if (count == 1) {
        task(0);
        return;
    }
    pool.run(count, task);
}

const DrawSummary *Replay::older_partner(std::uint32_t n) const {
    const std::int32_t o = n < older_of.size() ? older_of[n] : -1;
    return o >= 0 && static_cast<std::size_t>(o) < older.size() ? &older[static_cast<std::size_t>(o)] : nullptr;
}

// Whether two draws give prepare_draw and place_at the same bits to work from (a draw that is not skinned is prepared
// from its matrices, whether it is eligible, and its partner's eye and projection), so their transforms are the same.
bool Replay::same_transform(std::uint32_t a, std::uint32_t b) const {
    const auto same = [](const Matrix &x, const Matrix &y) { return std::memcmp(x.data(), y.data(), sizeof(Matrix)) == 0; };
    const DrawSummary &da = summaries_before[a], &db = summaries_before[b];
    if (da.skinned || db.skinned || da.eligible != db.eligible || !same(da.eye, db.eye) || !same(da.view, db.view) ||
        !same(da.projection, db.projection))
        return false;
    const DrawSummary *pa = older_partner(a), *pb = older_partner(b);
    if (pa == nullptr || pb == nullptr) return pa == pb;
    return same(pa->eye, pb->eye) && same(pa->projection, pb->projection);
}

void Replay::group_draws() {
    group_of_.assign(summaries_before.size(), 0);
    group_draw_.clear();
    group_hash_.clear();
    std::size_t capacity = 64;
    while (capacity < needed.size() * 2) capacity <<= 1;
    group_table_.assign(capacity, 0);
    const std::size_t mask = capacity - 1;
    for (const std::uint32_t n : needed) {
        auto group = static_cast<std::uint32_t>(group_draw_.size());
        std::uint64_t hash = 0;
        if (!summaries_before[n].skinned) {
            const auto mix = [&hash](const Matrix &m) {
                for (std::size_t i = 0; i < m.size(); i += 2) {
                    const std::uint64_t word = std::bit_cast<std::uint32_t>(m[i]) | std::uint64_t{std::bit_cast<std::uint32_t>(m[i + 1])} << 32u;
                    hash = (hash ^ word) * 0x9E3779B97F4A7C15ull;
                }
            };
            mix(summaries_before[n].eye);
            if (const DrawSummary *from = older_partner(n)) mix(from->eye);
            std::size_t at = static_cast<std::size_t>(hash >> 32u) & mask;
            for (; group_table_[at] != 0; at = (at + 1) & mask) {
                const std::uint32_t g = group_table_[at] - 1;
                if (group_hash_[g] == hash && same_transform(group_draw_[g], n)) {
                    group = g;
                    break;
                }
            }
            if (group == group_draw_.size()) group_table_[at] = group + 1;
        }
        if (group == group_draw_.size()) {
            group_draw_.push_back(n);
            group_hash_.push_back(hash);
        }
        group_of_[n] = group;
    }
}

// The most triangles of a draw that fades (small ones: dust, smoke, a flash), and of all the flip before's fading out.
constexpr std::size_t kFading = 128, kMostLeaving = 1024;

// Interpolation v2, once a flip: per draw what its transform needs whatever the moment, and the shown picture's 3D
// batches cut into shares of about the same number of triangles.
void Replay::prepare(const std::vector<BatchView> &now, const std::vector<BatchView> &before) {
    prepared = true;
    scene_voters_found_ = false;
    now_ = now;
    const std::vector<DrawSummary> &newer = summaries_before;
    // Each draw's triangles in both flips, in drawing order (a draw's triangles follow one another across batches).
    old_tris_.clear();
    old_first.assign(older.size(), 0);
    old_count.assign(older.size(), 0);
    old_batch_.assign(older.size(), -1);
    for (std::size_t i = 0; i < before.size(); ++i) {
        const BatchView &e = before[i];
        if (e.through) continue;
        for (const RawTriangle &tri : *e.raw) {
            if (tri.draw >= older.size()) continue;
            if (old_count[tri.draw]++ == 0) {
                old_first[tri.draw] = old_tris_.size();
                old_batch_[tri.draw] = static_cast<std::int32_t>(i);
            } else if (old_batch_[tri.draw] != static_cast<std::int32_t>(i)) {
                old_batch_[tri.draw] = -1;
            }
            old_tris_.push_back(&tri);
        }
    }
    find_leaving(now, before);
    std::size_t leaving = 0;
    // The shown flip's triangles in one pass: each draw's in drawing order, the draws its complete 3D batches need
    // (wanted_), and those batches cut into chunks.
    new_first.assign(newer.size(), 0);
    new_count.assign(newer.size(), 0);
    batch_ordinal_.assign(now.size(), 0);
    new_tris_.clear();
    draws.resize(newer.size()); // only the first draw of each group is read, and each is written whole below
    wanted_.assign(newer.size(), 0);
    new_fades_.assign(newer.size(), 0);
    chunks.clear();
    first_chunk.assign(now.size(), 0);
    constexpr std::size_t kChunk = 768;
    std::size_t ordinal = 0;
    for (std::size_t i = 0; i < now.size(); ++i) {
        const BatchView &e = now[i];
        batch_ordinal_[i] = ordinal;
        first_chunk[i] = chunks.size();
        if (e.through) continue;
        const bool complete = e.raw_complete;
        for (const RawTriangle &tri : *e.raw) {
            if (tri.draw < newer.size()) {
                if (new_count[tri.draw]++ == 0) {
                    new_first[tri.draw] = ordinal;
                    new_fades_[tri.draw] = e.fade != BatchView::Fade::None ? 1 : 0;
                }
                if (complete) wanted_[tri.draw] = 1;
            }
            new_tris_.push_back(&tri);
            ++ordinal;
        }
        if (!complete) continue;
        for (std::size_t from = 0; from < e.raw->size(); from += kChunk) chunks.push_back({i, from, std::min(e.raw->size(), from + kChunk)});
        const std::size_t from = leaving < leaving_.size() ? leaving_[leaving].first : 0;
        std::size_t to = from;
        for (; leaving < leaving_.size() && leaving_[leaving].batch == i; ++leaving) to = leaving_[leaving].first + leaving_[leaving].count;
        if (to != from) chunks.push_back({i, from, to, true});
    }
    chunk_out.resize(chunks.size());
    chunk_count.assign(chunks.size(), 0);
    chunk_fixed_.assign(chunks.size(), 0);
    for (std::size_t k = 0; k < chunks.size(); ++k) {
        const std::size_t room = (chunks[k].to - chunks[k].from) * 6;
        if (chunk_out[k].size() < room) chunk_out[k].resize(room);
    }
    needed.clear();
    for (std::size_t n = 0; n < newer.size(); ++n) {
        if (wanted_[n] != 0) needed.push_back(static_cast<std::uint32_t>(n));
    }
    // Which draws moved as many others did (the scenery, which moved only with the camera): those, and only those,
    // follow their own motion's arc (Draw::rigid). A monster or a hunter moved its own way and keeps its own motion
    // blended under the camera's, so it does not swing off its path while the camera turns.
    // Meshes drawn more than once in a flip (instances): only their skinned draws can be paired with another model.
    newer_key_draws_.reset(newer.size());
    for (const DrawSummary &d : newer) {
        if (d.eligible) newer_key_draws_.add(d.key_hash);
    }
    older_key_draws_.reset(older.size());
    for (const DrawSummary &d : older) {
        if (d.eligible) older_key_draws_.add(d.key_hash);
    }
    for (auto &[key, list] : older_instances_) list.clear();
    for (std::size_t i = 0; i < older.size(); ++i) {
        const DrawSummary &d = older[i];
        if (d.eligible && d.skinned && std::max(newer_key_draws_.count(d.key_hash), older_key_draws_.count(d.key_hash)) > 1u)
            older_instances_[d.key_hash].push_back(static_cast<std::uint32_t>(i));
    }
    for (auto &[key, list] : newer_instances_) list.clear();
    for (std::size_t i = 0; i < newer.size(); ++i) {
        const DrawSummary &d = newer[i];
        if (d.eligible && d.skinned && std::max(newer_key_draws_.count(d.key_hash), older_key_draws_.count(d.key_hash)) > 1u)
            newer_instances_[d.key_hash].push_back(static_cast<std::uint32_t>(i));
    }
    assign_instances();
    group_draws();
    motion_key_.assign(newer.size(), 0);
    motion_count_.reset(needed.size());
    motion_objects_.reset(needed.size());
    {
        for (const std::uint32_t n : needed) {
            // The rest of a group is the same object as its first draw, already counted.
            if (group_draw_[group_of_[n]] != n) continue;
            const std::int32_t o = n < older_of.size() ? older_of[n] : -1;
            if (o < 0 || static_cast<std::size_t>(o) >= older.size()) continue;
            const DrawSummary &from = older[static_cast<std::size_t>(o)], &to = summaries_before[n];
            const Matrix &eye_before = from.eye;
            const Matrix &eye_after = to.eye;
            Matrix before_inverse{};
            if (!affine_inverse(eye_before, before_inverse)) continue;
            const Matrix m = multiply(eye_after, before_inverse);
            // The motion as where it takes two points ahead of the eye, to the nearest unit (as the camera vote's
            // tolerance): the same motion found from different objects' matrices gives the same key.
            std::uint64_t key = 1469598103934665603ull;
            for (const std::array<float, 3> &p : {std::array<float, 3>{0, 0, -150}, std::array<float, 3>{0, 150, -800}}) {
                for (std::size_t r = 0; r < 3u; ++r) {
                    const float v = m[r] * p[0] + m[4u + r] * p[1] + m[8u + r] * p[2] + m[12u + r];
                    key = (key ^ static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(v)))) * 1099511628211ull;
                }
            }
            motion_key_[n] = key;
            // An object is one pair of eye matrices, however many draws share it (as in the camera vote).
            std::uint64_t object = 1469598103934665603ull;
            for (const Matrix *e : {&eye_before, &eye_after}) {
                for (const float f : *e) object = (object ^ std::bit_cast<std::uint32_t>(f)) * 1099511628211ull;
            }
            // An object counts once (its matrices give it one motion).
            if (motion_objects_.add(object) == 0) motion_count_.add(key);
        }
    }
    // Room for the points of the skinned draws (each a group of its own), filled by prepare_draw for those that deform.
    deform_at_.assign(newer.size(), 0);
    std::size_t deform_triangles = 0;
    for (const std::uint32_t n : group_draw_) {
        if (!newer[n].skinned) continue;
        deform_at_[n] = deform_triangles;
        deform_triangles += new_count[n];
    }
    if (deform_points_.size() < deform_triangles) deform_points_.resize(deform_triangles);
    find_same_models();
    in_shares(tasks_, group_draw_.size(), 256, [&](std::size_t first, std::size_t last) {
        for (std::size_t k = first; k < last; ++k) prepare_draw(group_draw_[k]);
    });
    // What fades (dust, smoke, a flash) goes from one flip's colours to the next as evenly as it moves, or it would step at every flip.
    // Small draws, and figures of any size (skinned): their light is worked out once a flip, and would step on a wing that turns.
    // Scenery keeps its colours, and is most of the triangles.
    fades_.assign(newer.size(), kSteady);
    for (const std::uint32_t n : needed) {
        const std::int32_t o = n < older_of.size() ? older_of[n] : -1;
        if (o < 0 || static_cast<std::size_t>(o) >= older.size()) continue;
        const bool figure = newer[n].skinned;
        if (figure && !lit_pairs) continue;
        const std::size_t oi = static_cast<std::size_t>(o), count = new_count[n];
        if (count == 0 || (count > kFading && !figure) || count != old_count[oi] || new_first[n] + count > new_tris_.size() || old_first[oi] + count > old_tris_.size()) continue;
        for (std::size_t k = 0; k < count && fades_[n] == kSteady; ++k) {
            for (int i = 0; i < 3; ++i) {
                const RawVertex &is = new_tris_[new_first[n] + k]->v[i], &was = old_tris_[old_first[oi] + k]->v[i];
                if (std::memcmp(is.color, was.color, 4) != 0 || std::memcmp(is.spec, was.spec, 3) != 0) fades_[n] = kPairFades;
            }
        }
    }
    static const bool judder = std::getenv("MHF_JUDDER_LOG") != nullptr;
    if (judder) measure_judder();
    soften_changes();
    static const bool effects = std::getenv("MHF_EFFECT_LOG") != nullptr;
    if (effects) log_changes(now);
}

// The flip before's effects that end with it, each given the last batch of the shown flip with the same state.
void Replay::find_leaving(const std::vector<BatchView> &now, const std::vector<BatchView> &before) {
    leaving_.clear();
    leaving_tris_.clear();
    fresh_.clear();
    replaced_ = 0;
    no_batch_ = over_limit_ = 0;
    if (!soft_pairs || !camera_motion.valid || older_viewports_.size() < older.size()) return;
    older_taken_.assign(older.size(), 0);
    for (const std::int32_t o : older_of) {
        if (o >= 0 && static_cast<std::size_t>(o) < older.size()) older_taken_[static_cast<std::size_t>(o)] = 1;
    }
    std::vector<std::uint8_t> &refused = refused_new_;
    refused.assign(summaries_before.size(), 0);
    for (const Matching::Refused &r : refused_) {
        if (r.older < older.size()) older_taken_[r.older] = 2;
        if (r.newer < refused.size()) refused[r.newer] = 1;
    }
    // How strong the game draws a triangle: the most of its corners' alpha, or colours.
    const auto strength = [](const RawTriangle &tri, BatchView::Fade by) {
        int most = 0;
        for (const RawVertex &v : tri.v)
            most = std::max(most, by == BatchView::Fade::Alpha ? int{v.color[3]} : std::max({int{v.color[0]}, int{v.color[1]}, int{v.color[2]}}));
        return most;
    };
    constexpr int kFaint = 48;
    for (std::size_t i = 0; i < now.size(); ++i) {
        const BatchView &e = now[i];
        if (e.fade == BatchView::Fade::None || e.through || !e.raw_complete) continue;
        bool open = false; // the last of fresh_ is the draw of the triangles being read
        std::uint32_t draw = 0xFFFFFFFFu;
        for (const RawTriangle &tri : *e.raw) {
            if (tri.draw != draw) {
                draw = tri.draw;
                open = draw < summaries_before.size() && summaries_before[draw].eligible && !summaries_before[draw].skinned &&
                       (draw >= older_of.size() || older_of[draw] < 0) && refused[draw] == 0;
                if (open) fresh_.push_back({draw, i, true});
            }
            if (open && strength(tri, e.fade) >= kFaint) fresh_.back().steady = false;
        }
    }
    const Matrix camera = rigid_at(camera_motion, 1.0f);
    const auto middle = [](const DrawSummary &d) {
        std::array<float, 3> at{};
        for (std::size_t k = 0; k < 3u && d.world_points != 0u; ++k) {
            at[k] = d.view[12u + k];
            for (std::size_t j = 0; j < 3u; ++j) at[k] += d.view[4u * j + k] * d.world_sum[j] / static_cast<float>(d.world_points);
        }
        return at;
    };
    const auto size_of = [](const DrawSummary &d) {
        return std::max({d.world_high[0] - d.world_low[0], d.world_high[1] - d.world_low[1], d.world_high[2] - d.world_low[2]});
    };
    // Whether the shown flip drew this one anew, from other points: the nearest effect of its state and about its size.
    const auto replaced = [&](const DrawSummary &d, const BatchView &was) {
        if (d.world_points == 0u) return false;
        const std::array<float, 3> p = middle(d);
        const float size = size_of(d);
        Fresh *best = nullptr;
        float least = 0.0f;
        for (Fresh &f : fresh_) {
            const DrawSummary &n = summaries_before[f.draw];
            if (now[f.batch].state != was.state || now[f.batch].fade != was.fade || n.world_points == 0u || new_replaces_[f.draw] != 0) continue;
            const float other = size_of(n), larger = std::max(size, other);
            if (larger > 1.5f * std::min(size, other)) continue;
            const std::array<float, 3> q = middle(n);
            float sum = 0.0f;
            for (std::size_t k = 0; k < 3u; ++k) {
                const float gap = q[k] - (camera[k] * p[0] + camera[4u + k] * p[1] + camera[8u + k] * p[2] + camera[12u + k]);
                sum += gap * gap;
            }
            const float reach = cut_thresholds.flat_effect_share * larger;
            if (sum > reach * reach || (best != nullptr && sum >= least)) continue;
            best = &f;
            least = sum;
        }
        if (best == nullptr) return false;
        new_replaces_[best->draw] = 1;
        best->steady = true;
        return true;
    };
    new_replaces_.assign(summaries_before.size(), 0);
    std::size_t triangles = 0;
    for (std::size_t i = 0; i < older.size(); ++i) {
        const DrawSummary &d = older[i];
        if (older_taken_[i] != 0 || !d.eligible || d.skinned || old_count[i] == 0 || old_count[i] > kFading || old_batch_[i] < 0) continue;
        const BatchView &was = before[static_cast<std::size_t>(old_batch_[i])];
        if (was.fade == BatchView::Fade::None) continue;
        if (replaced(d, was)) {
            ++replaced_;
            continue;
        }
        int strongest = 0;
        for (std::size_t j = 0; j < old_count[i]; ++j) strongest = std::max(strongest, strength(*old_tris_[old_first[i] + j], was.fade));
        if (strongest < kFaint) continue;
        std::size_t batch = now.size();
        while (batch-- > 0) {
            const BatchView &e = now[batch];
            if (e.fade == was.fade && e.state == was.state && !e.through && e.raw_complete && !e.raw->empty()) break;
        }
        if (batch >= now.size()) { // none
            ++no_batch_;
            continue;
        }
        if (triangles + old_count[i] > kMostLeaving) {
            ++over_limit_;
            continue;
        }
        triangles += old_count[i];
        leaving_.push_back({batch, static_cast<std::uint32_t>(i), 0, old_count[i]});
    }
    std::ranges::stable_sort(leaving_, {}, &Leaving::batch);
    for (std::size_t k = 0; k < leaving_.size(); ++k) {
        Leaving &l = leaving_[k];
        l.first = leaving_tris_.size();
        for (std::size_t j = 0; j < l.count; ++j) {
            leaving_tris_.push_back(*old_tris_[old_first[l.older] + j]);
            leaving_tris_.back().draw = static_cast<std::uint32_t>(summaries_before.size() + k);
        }
    }
}

void Replay::soften_changes() {
    softened_ = effects_change_ = false;
    for (const std::uint32_t n : needed) {
        if (new_fades_[n] != 0 && (fades_[n] != kSteady || draws[group_draw_[group_of_[n]]].kind != Draw::kFixed)) effects_change_ = true;
    }
    if (!soft_pairs || !camera_motion.valid) return;
    for (const Fresh &f : fresh_) {
        const std::uint32_t n = f.draw;
        if (f.steady || new_count[n] == 0 || new_count[n] > kFading) continue;
        if (draws[group_draw_[group_of_[n]]].kind != Draw::kFollow) continue;
        fades_[n] = kFadesIn;
        softened_ = effects_change_ = true;
    }
    if (leaving_.empty()) return;
    // Each is a draw and a group of its own, after the shown flip's.
    const std::size_t first = summaries_before.size(), count = first + leaving_.size();
    draws.resize(count);
    group_of_.resize(count);
    fades_.resize(count, kFadesOut);
    viewports_now.resize(count);
    for (std::size_t k = 0; k < leaving_.size(); ++k) {
        const DrawSummary &d = older[leaving_[k].older];
        const std::size_t n = first + k;
        Draw &out = draws[n];
        out = Draw{};
        out.fixed = multiply(d.projection, d.view);
        Matrix inverse{};
        if (affine_inverse(d.eye, inverse)) {
            // As the older camera saw it, then moved with the camera.
            out.kind = Draw::kFollow;
            out.own = d.eye;
            out.back = multiply(inverse, d.view);
            out.projection_new = d.projection;
        }
        viewports_now[n] = older_viewports_[leaving_[k].older];
        group_of_[n] = static_cast<std::uint32_t>(group_draw_.size());
        group_draw_.push_back(static_cast<std::uint32_t>(n));
    }
    softened_ = effects_change_ = true;
}

// MHF_EFFECT_LOG=1: one line for each flip with effects that have no partner, by the number of its first picture between.
// "followed" are pairs believed past max_flat_effect_motion; "new" and "ended" have no partner at all; "refused" are pairs given up, with how far the farthest had moved.
void Replay::log_changes(const std::vector<BatchView> &now) const {
    const auto size_of = [](const DrawSummary &d) {
        float size = 0.0f;
        for (std::size_t k = 0; k < 3u && d.world_points != 0u; ++k) size = std::max(size, d.world_high[k] - d.world_low[k]);
        return size;
    };
    std::vector<std::uint8_t> old_refused(older.size(), 0), new_refused(summaries_before.size(), 0);
    std::size_t refused = 0, fresh = 0, ended = 0, in = 0, big = 0, other = 0;
    float moved = 0.0f, refused_size = 0.0f, fresh_size = 0.0f, ended_size = 0.0f;
    for (const Matching::Refused &r : refused_) {
        old_refused[r.older] = 1;
        new_refused[r.newer] = 1;
        if (new_fades_[r.newer] == 0) continue;
        ++refused;
        moved = std::max(moved, r.distance);
        refused_size = std::max({refused_size, size_of(older[r.older]), size_of(summaries_before[r.newer])});
    }
    for (const std::uint32_t n : needed) {
        const DrawSummary &d = summaries_before[n];
        if (!d.eligible || d.skinned || new_count[n] == 0 || (n < older_of.size() && older_of[n] >= 0)) continue;
        if (new_fades_[n] == 0) {
            ++other;
            continue;
        }
        if (fades_[n] == kFadesIn) ++in;
        if (new_count[n] > kFading) ++big;
        if (new_refused[n] != 0) continue;
        ++fresh;
        fresh_size = std::max(fresh_size, size_of(d));
    }
    for (std::size_t i = 0; i < older.size() && i < older_taken_.size(); ++i) {
        if (older_taken_[i] != 0 || old_refused[i] != 0 || !older[i].eligible || older[i].skinned || old_count[i] == 0) continue;
        ++ended;
        ended_size = std::max(ended_size, size_of(older[i]));
    }
    if (refused + fresh + ended + other + followed_ + reordered_ == 0 && effect_turn_ < 10.0f) return;
    std::size_t effects = 0;
    for (const BatchView &e : now) effects += e.fade != BatchView::Fade::None ? 1u : 0u;
    std::fprintf(stderr, "[effects %llu] followed %u (moved up to %.0f), turned up to %.0f deg, not in drawing order %u, new %zu (up to %.0f units), drawn anew %zu, refused %zu (up to %.0f units, moved %.0f), ended %zu (up to %.0f units), "
                         "faded in %zu, out %zu (%zu triangles), too big %zu, no batch %zu, over the limit %zu, new and not an effect %zu, "
                         "effect batches %zu\n",
                 static_cast<unsigned long long>(flip_label), followed_, static_cast<double>(followed_motion_), static_cast<double>(effect_turn_), reordered_, fresh, static_cast<double>(fresh_size), replaced_, refused, static_cast<double>(refused_size),
                 static_cast<double>(moved), ended, static_cast<double>(ended_size), in, leaving_.size(), leaving_tris_.size(), big, no_batch_,
                 over_limit_, other, effects);
}

// MHF_JUDDER_LOG. For each group with a partner: up to six of its points where the flip before drew them (t 0), where
// the pictures between place them (0.25, 0.5, 0.75, as at four pictures a flip) and where the shown flip drew them (1),
// on the PSP's screen. Travelling evenly, each of the four steps is a quarter of the way; a piece that stands still
// and then jumps (or jumps at either flip) has one step much longer. The point that jumps most stands for its draw.
void Replay::measure_judder() {
    Judder &j = judder_;
    ++j.flips;
    Matrix cameras[3];
    for (int i = 0; i < 3; ++i) cameras[i] = rigid_at(camera_motion, 0.25f * static_cast<float>(i + 1));
    const auto screen = [](const Matrix &m, const float *p, const std::array<float, 8> &vp, float &x, float &y) {
        const float cx = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
        const float cy = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
        const float cw = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15];
        if (!(cw > 1e-3f)) return false;
        x = cx / cw * vp[0] + vp[3] - vp[6]; // on the PSP's screen (480 x 272)
        y = cy / cw * vp[1] + vp[4] - vp[7];
        return true;
    };
    const auto apply3 = [](const Matrix &m, const float *p, float *out) {
        for (int r = 0; r < 3; ++r) out[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r];
    };
    for (std::size_t k = 0; k < group_draw_.size(); ++k) {
        const std::uint32_t n = group_draw_[k];
        if (n >= summaries_before.size() || n >= viewports_now.size() || new_count[n] == 0) continue;
        const std::int32_t o = n < older_of.size() ? older_of[n] : -1;
        if (o < 0 || static_cast<std::size_t>(o) >= older.size()) {
            // Why a skinned draw has no partner: its mesh was not drawn the flip before (it appeared), or it was and
            // the pair was refused (moved too far on its own) or left over.
            const DrawSummary &lone = summaries_before[n];
            if (lone.skinned && lone.eligible) {
                if (older_key_draws_.count(lone.key_hash) == 0) {
                    ++j.lone_new_key;
                    if (j.lone_example.empty()) {
                        char buf[200];
                        std::snprintf(buf, sizeof buf, "new %016llx v %08x i %08x t %08x vt %08x n %u eye %.0f %.0f %.0f",
                                      static_cast<unsigned long long>(lone.key_hash), lone.vertex_address, lone.index_address,
                                      lone.texture_address, lone.vertex_type, lone.count, lone.eye[12], lone.eye[13], lone.eye[14]);
                        j.lone_example = buf;
                    }
                } else {
                    ++j.lone_same_key;
                }
            }
            continue;
        }
        const std::size_t oi = static_cast<std::size_t>(o);
        const DrawSummary &now = summaries_before[n], &then = older[oi];
        const Draw &d = draws[n];
        int way;
        if (d.deform) way = 0;
        else if (now.skinned && old_count[oi] == new_count[n]) way = 1; // refused (instances)
        else if (now.skinned) way = 2;                                  // another count of points
        else if (d.kind == Draw::kBlend) way = d.rigid ? 3 : 4;         // as a whole: scenery's arc, or blended
        else if (d.kind == Draw::kStill) way = 5;
        else if (d.kind == Draw::kFollow) way = 6;
        else way = 7;
        const std::array<float, 8> &vp = viewports_now[n];
        const Matrix old_fixed = multiply(then.projection, then.view);
        Matrix transforms[3], views[3];
        for (int i = 0; i < 3; ++i) transform_group(group_of_[n], cameras[i], 0.25f * static_cast<float>(i + 1), transforms[i], views[i]);
        const bool pointwise = old_count[oi] == new_count[n];
        // The points: six spread over the draw, or (another count) the middle of all of them.
        float best_jump = 0.0f, best_total = 0.0f, best_largest = 0.0f, first_move = -1.0f;
        const int samples = pointwise ? 6 : 1;
        for (int sample = 0; sample < samples; ++sample) {
            float pn[3] = {0, 0, 0}, po[3] = {0, 0, 0};
            if (pointwise) {
                const std::size_t index = static_cast<std::size_t>(sample) * new_count[n] / 6u;
                if (new_first[n] + index >= new_tris_.size() || old_first[oi] + index >= old_tris_.size()) break;
                const float *a = new_tris_[new_first[n] + index]->v[0].world, *b = old_tris_[old_first[oi] + index]->v[0].world;
                for (int r = 0; r < 3; ++r) pn[r] = a[r], po[r] = b[r];
            } else {
                for (std::size_t i = 0; i < new_count[n] && new_first[n] + i < new_tris_.size(); ++i)
                    for (int r = 0; r < 3; ++r) pn[r] += new_tris_[new_first[n] + i]->v[0].world[r] / static_cast<float>(new_count[n]);
                for (std::size_t i = 0; i < old_count[oi] && old_first[oi] + i < old_tris_.size(); ++i)
                    for (int r = 0; r < 3; ++r) po[r] += old_tris_[old_first[oi] + i]->v[0].world[r] / static_cast<float>(old_count[oi]);
            }
            float x[5], y[5];
            bool ok = screen(old_fixed, po, vp, x[0], y[0]) && screen(d.fixed, pn, vp, x[4], y[4]);
            for (int i = 0; i < 3 && ok; ++i) {
                const float t = 0.25f * static_cast<float>(i + 1);
                if (d.deform) {
                    float mn[3], mo[3], m[3];
                    apply3(d.back, pn, mn);
                    apply3(d.back_old, po, mo);
                    for (int r = 0; r < 3; ++r) m[r] = mo[r] + (mn[r] - mo[r]) * t;
                    ok = screen(views[i], m, vp, x[i + 1], y[i + 1]);
                } else {
                    ok = screen(transforms[i], pn, vp, x[i + 1], y[i + 1]);
                }
            }
            if (!ok) continue;
            bool on_screen = true; // points far off the screen (near the eye) swing wildly when projected: left out
            for (int i = 0; i < 5; ++i) on_screen &= x[i] > -20.0f && x[i] < 500.0f && y[i] > -20.0f && y[i] < 292.0f;
            if (!on_screen) continue;
            float total = 0.0f, largest = 0.0f;
            for (int i = 0; i < 4; ++i) {
                const float step = std::hypot(x[i + 1] - x[i], y[i + 1] - y[i]);
                total += step;
                largest = std::max(largest, step);
            }
            if (first_move < 0.0f) first_move = std::hypot(x[4] - x[0], y[4] - y[0]);
            const float jump = largest - total / 4.0f;
            if (jump >= best_jump) best_jump = jump, best_total = total, best_largest = largest;
            if (jump > j.top_jump && total > 4.0f) {
                j.top_jump = jump;
                char buf[512];
                float mn[3], mo[3];
                apply3(d.back, pn, mn);
                apply3(d.back_old, po, mo);
                std::snprintf(buf, sizeof buf,
                              "%016llx way %d kind %d rigid %d tris %zu/%zu sample %d: x %.1f %.1f %.1f %.1f %.1f y %.1f %.1f %.1f %.1f %.1f;"
                              " eye t %.0f %.0f %.0f -> %.0f %.0f %.0f; model %.1f %.1f %.1f -> %.1f %.1f %.1f; cam %d",
                              static_cast<unsigned long long>(now.key_hash), way, static_cast<int>(d.kind), d.rigid ? 1 : 0,
                              new_count[n], old_count[oi], sample, x[0], x[1], x[2], x[3], x[4], y[0], y[1], y[2], y[3], y[4],
                              then.eye[12], then.eye[13], then.eye[14], now.eye[12], now.eye[13], now.eye[14],
                              mo[0], mo[1], mo[2], mn[0], mn[1], mn[2], camera_motion.valid ? 1 : 0);
                j.top = buf;
            }
        }
        if (first_move >= 0.0f) {
            Suspect c{};
            c.key = now.key_hash;
            c.way = way;
            c.skinned = now.skinned;
            c.instances = static_cast<std::uint32_t>(newer_key_draws_.count(now.key_hash));
            c.move = first_move;
            c.jump = best_jump;
            for (int r = 0; r < 3; ++r) c.from[r] = then.eye[12 + r], c.to[r] = now.eye[12 + r];
            for (int r = 0; r < 3; ++r) c.size[r] = now.world_points != 0u ? now.world_high[r] - now.world_low[r] : -1.0f;
            std::sort(c.size, c.size + 3, std::greater<float>());
            suspects_.push_back(c);
        }
        if (best_total > 1.0f) {
            ++j.moving[way];
            if (best_largest > 0.5f * best_total) ++j.jumping[way]; // over twice an even step
            j.px[way] += best_jump;
            auto &w = j.worst[now.key_hash];
            w.first += best_jump;
            w.second = static_cast<std::uint32_t>(way);
        }
        if (first_move >= 0.0f && newer_key_draws_.count(now.key_hash) == 1u) {
            auto it = j.last_move.find(now.key_hash);
            if (it != j.last_move.end() && it->second < 0.05f && first_move > 2.0f) ++j.still_then_moving;
            j.last_move[now.key_hash] = first_move;
        }
    }
    find_suspects();
}

// MHF_SUSPECTS: pairs that look wrong (a piece paired with another object's sweeps across the pictures between), and
// what is blended as a whole across a big part of the screen. Logged as "[suspect <flip's first picture>]"; with MHF_VK_DUMP, the flip's pictures are dumped.
void Replay::find_suspects() {
    static const bool on = std::getenv("MHF_SUSPECTS") != nullptr;
    if (!on) {
        suspects_.clear();
        return;
    }
    int shown = 0;
    for (const Suspect &c : suspects_) {
        // A skinned instance whose own matrix jumped far in one flip: paired with another object's (another monster's,
        // one far off), it sweeps from there across the pictures between. A piece moving fast with its own model is no
        // suspect (an arm's swing).
        const float dx = c.to[0] - c.from[0], dy = c.to[1] - c.from[1], dz = c.to[2] - c.from[2];
        const bool outlier = c.skinned && c.instances > 1u && dx * dx + dy * dy + dz * dz > 300.0f * 300.0f && c.move > 30.0f;
        // Blended as a whole across a quarter of the screen and more, its place moved too (a bolt drawn anew where the
        // last one was only changes its shape: nothing sweeps).
        const bool far = !c.skinned && (c.way == 3 || c.way == 4) && c.move > 120.0f && dx * dx + dy * dy + dz * dz > 60.0f * 60.0f;
        if (!outlier && !far) continue;
        suspect_label = flip_label;
        if (++shown > 6) continue;
        std::fprintf(stderr, "[suspect %llu] %s %016llx way %d inst %u move %.0f jump %.0f eye %.0f %.0f %.0f -> %.0f %.0f %.0f size %.0f %.0f %.0f\n",
                     static_cast<unsigned long long>(flip_label), outlier ? "outlier" : "far", static_cast<unsigned long long>(c.key), c.way,
                     c.instances, c.move, c.jump, c.from[0], c.from[1], c.from[2], c.to[0], c.to[1], c.to[2], c.size[0], c.size[1], c.size[2]);
    }
    suspects_.clear();
}

// How far the draw's points moved in the model between the two flips, and the box they fill now.
Replay::PointsMoved Replay::points_moved(const Draw &d, std::size_t count) const {
    PointsMoved out;
    if (d.old_first + count > old_tris_.size() || d.new_first + count > new_tris_.size()) return out;
    for (std::size_t k = 0; k < count; ++k) {
        const RawTriangle &now = *new_tris_[d.new_first + k], &then = *old_tris_[d.old_first + k];
        for (int i = 0; i < 3; ++i) {
            const float *a = now.v[i].world, *b = then.v[i].world;
            float dist = 0.0f;
            for (int row = 0; row < 3; ++row) {
                const float now_at = d.back[row] * a[0] + d.back[4 + row] * a[1] + d.back[8 + row] * a[2] + d.back[12 + row];
                const float then_at = d.back_old[row] * b[0] + d.back_old[4 + row] * b[1] + d.back_old[8 + row] * b[2] + d.back_old[12 + row];
                out.lo[row] = std::min(out.lo[row], now_at);
                out.hi[row] = std::max(out.hi[row], now_at);
                dist += (now_at - then_at) * (now_at - then_at);
            }
            out.moved = std::max(out.moved, dist);
        }
    }
    out.known = true;
    return out;
}

void Replay::PointsMoved::add(const PointsMoved &other) noexcept {
    for (int row = 0; row < 3; ++row) {
        lo[row] = std::min(lo[row], other.lo[row]);
        hi[row] = std::max(hi[row], other.hi[row]);
    }
    moved = std::max(moved, other.moved);
    known = true;
}

// The same model, point for point: no point moves more than half the model's size (the diagonal of its box) in one flip.
bool Replay::PointsMoved::same_model() const noexcept {
    float size = 0.0f; // squared
    for (int row = 0; row < 3; ++row) size += (hi[row] - lo[row]) * (hi[row] - lo[row]);
    return known && moved <= std::max(0.25f * size, 1.0f);
}

bool Replay::shared_mesh(const DrawSummary &d) const {
    return std::max(newer_key_draws_.count(d.key_hash), older_key_draws_.count(d.key_hash)) > 1u;
}

// Freedom draws a herd or a crowd from one mesh; a piece paired with the same piece of another animal or villager would
// blend each point from one to the other (long thin triangles across the picture). So the instances of one mesh are
// checked point for point (PointsMoved::same_model). The check is made on the whole animal, not on each draw: Freedom
// Unite draws a Popo as some 520 strips of a few triangles, and a strip of a head that shakes moves by more than half
// its own size in one flip (upstream, #329). An animal is a run of skinned draws with one world matrix and no mesh twice;
// the pieces that came from the same animal as most of it are judged together, and a piece paired with another animal's
// is judged alone, by its own size.
void Replay::find_same_models() {
    const std::vector<DrawSummary> &newer = summaries_before;
    same_model_.assign(newer.size(), 0);
    pieces_.clear();
    bool unsure = false; // a piece assign_instances has not settled
    for (const std::uint32_t n : group_draw_) {
        const DrawSummary &d = newer[n];
        const std::int32_t o = n < older_of.size() ? older_of[n] : -1;
        if (!d.skinned || new_count[n] == 0 || o < 0 || static_cast<std::size_t>(o) >= older.size()) continue;
        if (new_count[n] != old_count[static_cast<std::size_t>(o)] || !shared_mesh(d)) continue;
        pieces_.push_back({n, static_cast<std::uint32_t>(o), {}});
        unsure = unsure || assigned_[n] == 0;
    }
    if (!unsure) return;
    in_shares(tasks_, pieces_.size(), 64, [&](std::size_t first, std::size_t last) {
        for (std::size_t k = first; k < last; ++k) {
            Piece &p = pieces_[k];
            const DrawSummary &d = newer[p.now], &from = older[p.then];
            Matrix eye_inverse{}, older_inverse{};
            if (!affine_inverse(d.eye, eye_inverse) || !affine_inverse(from.eye, older_inverse)) continue;
            Draw at{};
            at.old_first = old_first[p.then];
            at.new_first = new_first[p.now];
            at.back = multiply(eye_inverse, d.view);
            at.back_old = multiply(older_inverse, from.view);
            p.moved = points_moved(at, new_count[p.now]);
        }
    });
    const std::vector<DrawSummary> *flips[2] = {&newer, &older};
    for (std::size_t f = 0; f < 2; ++f) {
        const std::vector<DrawSummary> &all = *flips[f];
        body_[f].assign(all.size(), 0);
        std::unordered_map<std::uint64_t, std::uint32_t> last_body; // of each mesh
        const DrawSummary *before = nullptr;
        std::uint32_t body = 0;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const DrawSummary &d = all[i];
            if (!d.eligible || !d.skinned) {
                before = nullptr;
                continue;
            }
            const auto seen = last_body.find(d.key_hash);
            if (before == nullptr || before->world != d.world || before->view != d.view ||
                (seen != last_body.end() && seen->second == body))
                ++body;
            last_body[d.key_hash] = body;
            body_[f][i] = body;
            before = &d;
        }
    }
    struct Animal {
        PointsMoved moved;
        std::uint32_t pieces = 0;
    };
    std::unordered_map<std::uint64_t, Animal> animals; // by the animal now and the one before
    std::unordered_map<std::uint32_t, std::uint32_t> most; // for each animal now, the most pieces that came from one animal
    const auto animal_of = [&](const Piece &p) { return (std::uint64_t{body_[0][p.now]} << 32u) | body_[1][p.then]; };
    for (const Piece &p : pieces_) {
        if (!p.moved.known) continue;
        Animal &animal = animals[animal_of(p)];
        animal.moved.add(p.moved);
        std::uint32_t &pieces = most[body_[0][p.now]];
        pieces = std::max(pieces, ++animal.pieces);
    }
    for (const Piece &p : pieces_) {
        if (!p.moved.known) continue;
        const Animal &animal = animals[animal_of(p)];
        const bool whole = animal.pieces == most[body_[0][p.now]];
        same_model_[p.now] = (whole ? animal.moved : p.moved).same_model() ? 1 : 0;
    }
}

float Replay::largest_move(const Draw &d, std::size_t count, std::size_t older_index) const {
    return largest_move(d.back, d.new_first, count, older_index);
}

float Replay::largest_move(const Matrix &back_now, std::size_t new_at, std::size_t count, std::size_t older_index) const {
    if (older_index >= older.size() || older_index >= old_count.size() || old_count[older_index] != count) return -1.0f;
    const std::size_t first = old_first[older_index];
    if (first + count > old_tris_.size() || new_at + count > new_tris_.size()) return -1.0f;
    Matrix inverse{};
    if (!affine_inverse(older[older_index].eye, inverse)) return -1.0f;
    const Matrix back = multiply(inverse, older[older_index].view);
    const Columns4 to_now(back_now.data()), to_then(back.data());
    float moved = 0.0f;
    for (std::size_t k = 0; k < count; ++k) {
        const RawTriangle &now = *new_tris_[new_at + k], &then = *old_tris_[first + k];
        for (int i = 0; i < 3; ++i) {
            const float *a = now.v[i].world, *b = then.v[i].world;
            const Lanes4 off = to_now.at(a[0], a[1], a[2]) - to_then.at(b[0], b[1], b[2]), squared = off * off;
            moved = std::max(moved, squared[0] + squared[1] + squared[2]);
        }
    }
    return moved;
}

bool Replay::nearest_instance(const Draw &d, std::size_t count, std::size_t partner, std::uint64_t key) const {
    const float own = largest_move(d, count, partner);
    if (own < 0.0f) return false;
    const auto it = older_instances_.find(key);
    if (it == older_instances_.end()) return false;
    bool others = false;
    for (const std::uint32_t other : it->second) {
        if (other == partner) continue;
        const float move = largest_move(d, count, other);
        if (move < 0.0f) continue;
        others = true;
        // Clearly nearer: at most half the way to any other (squared: a quarter).
        if (own > 0.25f * move) return false;
    }
    return others;
}

void Replay::assign_instances() {
    assigned_.assign(summaries_before.size(), 0);
    if (older_of.size() != summaries_before.size()) return;
    for (const auto &[key, now] : newer_instances_) {
        const auto it = older_instances_.find(key);
        if (it == older_instances_.end()) continue;
        const std::vector<std::uint32_t> &then = it->second;
        const std::size_t k = now.size();
        if (k < 2 || k > 4 || then.size() != k) continue;
        const std::size_t count = new_count[now[0]];
        bool usable = count > 0;
        for (const std::uint32_t n : now) usable = usable && new_count[n] == count;
        float cost[4][4]{};
        for (std::size_t i = 0; i < k && usable; ++i) {
            const DrawSummary &d = summaries_before[now[i]];
            Matrix inverse{};
            usable = affine_inverse(d.eye, inverse);
            const Matrix back = multiply(inverse, d.view);
            for (std::size_t j = 0; j < k && usable; ++j) {
                cost[i][j] = largest_move(back, new_first[now[i]], count, then[j]);
                usable = cost[i][j] >= 0.0f;
                // Points are compared in the model; instances placed by their own matrices (two monsters, a monster and
                // one far off) are compared where they stand too: the same pose far away is another one.
                const Matrix &e = older[then[j]].eye;
                const float dx = d.eye[12] - e[12], dy = d.eye[13] - e[13], dz = d.eye[14] - e[14];
                cost[i][j] += dx * dx + dy * dy + dz * dz;
            }
        }
        if (!usable) continue;
        // Every way of pairing them (at most 24): the one that moves them least, all together.
        std::array<std::size_t, 4> order{0, 1, 2, 3}, best{};
        float best_sum = -1.0f;
        do {
            float sum = 0.0f;
            for (std::size_t i = 0; i < k; ++i) sum += cost[i][order[i]];
            if (best_sum < 0.0f || sum < best_sum) best_sum = sum, best = order;
        } while (std::next_permutation(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(k)));
        for (std::size_t i = 0; i < k; ++i) {
            older_of[now[i]] = static_cast<std::int32_t>(then[best[i]]);
            assigned_[now[i]] = 1;
        }
    }
}

// An animated model whose own transform turned more than a quarter turn in one flip. Freedom Unite turns a hunter who
// stops and runs back by 180 degrees in one frame, and plays an animation that starts facing the other way: on the
// screen the hunter hardly moves. Blended in the model, every point went through the middle of the body and the hunter
// was a thin strip in the in-between pictures (issue #245). The points are then blended where they are in the world, as
// the older camera saw them, and follow the camera. A model that did turn that far on the screen is not blended: there
// is no path to follow between the two poses, so it is shown in its new one.
void Replay::turn_about(Draw &out, const DrawSummary &now, const DrawSummary &then, std::size_t count) const {
    constexpr float kQuarterTurn = 90.0f;
    if (rotation_angle_degrees(out.older_eye, out.own) <= kQuarterTurn) return;
    const Matrix back = camera_motion.valid ? multiply(camera_motion.inverse, now.view) : now.view;
    if (out.deform) {
        // How far a point is from where it was, squared, with each flip's points taken to one space.
        const auto gap = [](const Matrix &a, const float *p, const Matrix &b, const float *q) {
            float sum = 0.0f;
            for (std::size_t row = 0; row < 3; ++row) {
                const float d = (a[row] * p[0] + a[4 + row] * p[1] + a[8 + row] * p[2] + a[12 + row]) -
                                (b[row] * q[0] + b[4 + row] * q[1] + b[8 + row] * q[2] + b[12 + row]);
                sum += d * d;
            }
            return sum;
        };
        float in_model = 0.0f, in_world = 0.0f;
        for (std::size_t k = 0; k < count; ++k) {
            const RawTriangle *a = new_tris_[out.new_first + k], *b = old_tris_[out.old_first + k];
            if (a == nullptr || b == nullptr) continue;
            for (int i = 0; i < 3; ++i) {
                in_model += gap(out.back, a->v[i].world, out.back_old, b->v[i].world);
                in_world += gap(back, a->v[i].world, then.view, b->v[i].world);
            }
        }
        out.deform = in_world < in_model;
    }
    Matrix same{};
    same[0] = same[5] = same[10] = same[15] = 1.0f;
    out.older_eye = out.own = same; // both in the older camera's eye space: only the camera and the points move
    out.rigid = false;
    out.back = back;
    out.back_old = then.view;
}


// A deforming draw's points in the model now and then, for place_batch (which blends them for each picture): the
// same sums it would make for every picture, made once.
void Replay::deform_points(Draw &d, std::uint32_t n) {
    d.deform_at = deform_at_[n];
    d.deform_count = 0;
    const Columns4 back(d.back.data()), back_old(d.back_old.data());
    for (std::size_t k = 0; k < new_count[n]; ++k) {
        if (d.old_first + k >= old_tris_.size() || d.new_first + k >= new_tris_.size()) break;
        const RawTriangle &tri = *new_tris_[d.new_first + k], &was = *old_tris_[d.old_first + k];
        DeformTriangle &out = deform_points_[d.deform_at + k];
        for (int i = 0; i < 3; ++i) {
            const float *p = tri.v[i].world, *w = was.v[i].world;
            const Lanes4 now_at = back.at(p[0], p[1], p[2]), then_at = back_old.at(w[0], w[1], w[2]);
            std::memcpy(out.now[i], &now_at, sizeof now_at);
            std::memcpy(out.then[i], &then_at, sizeof then_at);
        }
        ++d.deform_count;
    }
}

void Replay::prepare_draw(std::uint32_t n) {
    {
        const DrawSummary &d = summaries_before[n];
        Draw &out = draws[n];
        out = Draw{};
        out.fixed = multiply(d.projection, d.view); // as drawn
        const Matrix &eye = d.eye;
        Matrix eye_inverse{};
        if (!affine_inverse(eye, eye_inverse)) return;
        // A point in the world (after the world matrix) is in eye space through the view; there, eye_inverse takes it
        // back to the model.
        out.back = multiply(eye_inverse, d.view);
        out.projection_new = d.projection;
        const std::int32_t o = n < older_of.size() ? older_of[n] : -1;
        if (d.skinned && new_count[n] > 0 && !(o >= 0 && static_cast<std::size_t>(o) < older.size())) {
            skinned_[0].fetch_add(1, std::memory_order_relaxed);
        }
        if (o >= 0 && static_cast<std::size_t>(o) < older.size()) {
            const DrawSummary &from = older[static_cast<std::size_t>(o)];
            out.older_eye = from.eye;
            out.projection_old = from.projection;
            const std::size_t oi = static_cast<std::size_t>(o);
            Matrix older_inverse{};
            if (d.skinned && new_count[n] > 0 && new_count[n] != old_count[oi]) skinned_[1].fetch_add(1, std::memory_order_relaxed);
            if (d.skinned && new_count[n] > 0 && new_count[n] == old_count[oi] &&
                affine_inverse(out.older_eye, older_inverse)) {
                out.deform = true;
                out.old_first = old_first[oi];
                out.new_first = new_first[n];
                out.back_old = multiply(older_inverse, from.view);
                // A mesh drawn once in both flips has its partner for certain (the hunter's pieces); instances of one
                // mesh (a herd) are checked, animal by animal (find_same_models).
                if (shared_mesh(d))
                    out.deform = assigned_[n] != 0 || same_model_[n] != 0 ||
                                 nearest_instance(out, new_count[n], oi, d.key_hash);
                skinned_[out.deform ? 3 : 2].fetch_add(1, std::memory_order_relaxed);
            }
            if (out.older_eye == eye) {
                // Fixed in eye space (blend_eye keeps it): at most the projection changes.
                if (from.projection == d.projection && !out.deform) return;
                out.kind = Draw::kStill;
                out.own = eye;
                if (out.deform) deform_points(out, n);
                return;
            }
            out.kind = Draw::kBlend;
            // Its own arc only for scenery: a motion several objects share (motion_count_).
            constexpr std::uint32_t kScenery = 6;
            out.rigid = motion_count_.count(motion_key_[n]) >= kScenery &&
                        rigid_between(out.older_eye, eye, out.motion);
            // The newer transform as the older camera would have seen it (blend_eye).
            out.own = camera_motion.valid ? multiply(camera_motion.inverse, eye) : eye;
            if (d.skinned) turn_about(out, d, from, new_count[n]);
            if (out.deform) deform_points(out, n);
        } else if (camera_motion.valid && d.eligible) {
            // No partner (drawn only in this flip): it moves with the camera only.
            out.kind = Draw::kFollow;
            out.own = multiply(camera_motion.inverse, eye);
        }
    }
}

// Interpolation v2: the batch's triangles before clipping, each moved by its draw's transform at this moment
// (transforms_), clipped against the near plane, dropped when a point leaves the GE's space (guard_band), and placed on
// the screen through its draw's viewport, as Ge::draw_triangle does for the flip itself.
// From u to the fog, a RawVertex and a ScreenVertex are the same.
constexpr std::size_t kLook = sizeof(RawVertex) - offsetof(RawVertex, u);
static_assert(kLook == sizeof(ScreenVertex) - offsetof(ScreenVertex, u) && offsetof(RawVertex, fog) - offsetof(RawVertex, u) == offsetof(ScreenVertex, fog) - offsetof(ScreenVertex, u));

// A triangle of a draw that fades (fades_), the `ordinal`th of the flip's, with its colours at this moment.
RawTriangle Replay::fade(const RawTriangle &tri, std::size_t ordinal, BatchView::Fade by) const {
    RawTriangle out = tri;
    if (fades_[tri.draw] != kPairFades) {
        const float much = fades_[tri.draw] == kFadesIn ? t_ : 1.0f - t_;
        for (RawVertex &v : out.v) {
            if (by == BatchView::Fade::Alpha) v.color[3] = to_byte(static_cast<float>(v.color[3]) * much);
            if (by != BatchView::Fade::Colour) continue;
            for (int c = 0; c < 3; ++c) {
                v.color[c] = to_byte(static_cast<float>(v.color[c]) * much);
                v.spec[c] = to_byte(static_cast<float>(v.spec[c]) * much);
            }
        }
        return out;
    }
    const std::size_t index = ordinal - new_first[tri.draw], o = static_cast<std::size_t>(older_of[tri.draw]);
    if (index >= old_count[o]) return out;
    const RawTriangle &was = *old_tris_[old_first[o] + index];
    for (int i = 0; i < 3; ++i) {
        for (int c = 0; c < 4; ++c) {
            const float then = was.v[i].color[c], now = tri.v[i].color[c];
            out.v[i].color[c] = to_byte(then + (now - then) * t_);
        }
        for (int c = 0; c < 3; ++c) {
            const float then = was.v[i].spec[c], now = tri.v[i].spec[c];
            out.v[i].spec[c] = to_byte(then + (now - then) * t_);
        }
    }
    return out;
}

std::size_t Replay::place_batch(std::size_t batch, const BatchView &entry, std::size_t from, std::size_t to,
                                ScreenVertex *out, bool &fixed) const {
    struct Clip {
        float x, y, z, w;
        const RawVertex *r;
        float u, v, fog, color[4], spec[3];
    };
    const auto lerp = [](const Clip &p, const Clip &q, float s) {
        Clip c = p;
        const auto l = [s](float a, float b) { return a + (b - a) * s; };
        c.x = l(p.x, q.x); c.y = l(p.y, q.y); c.z = l(p.z, q.z); c.w = l(p.w, q.w);
        c.u = l(p.u, q.u); c.v = l(p.v, q.v); c.fog = l(p.fog, q.fog);
        for (int k = 0; k < 4; ++k) c.color[k] = l(p.color[k], q.color[k]);
        for (int k = 0; k < 3; ++k) c.spec[k] = l(p.spec[k], q.spec[k]);
        return c;
    };
    const auto left_out = [this](const Lanes4 (&p)[3]) {
        std::array<std::array<float, 4>, 3> corners;
        for (std::size_t i = 0; i < 3; ++i) corners[i] = {p[i][0], p[i][1], p[i][2], p[i][3]};
        left_out_.add(corners);
    };
    std::size_t count = 0;
    // The draw of the triangles before (a draw's triangles follow one another): its transform and viewport copied, so
    // that writing the vertices out does not make them read again.
    std::uint32_t current = 0xFFFFFFFFu;
    Columns4 m, view, back, back_old; // of the group: to the screen at once, and for what deforms by way of the model
    std::array<float, 8> vp{};
    Lanes4 scale{}, centre{};
    const Draw *draw = nullptr;
    const RawTriangle *const raw = entry.raw->data();
    const DeformTriangle *const deform = deform_points_.data();
    const gpu::GuardBand band = guard_band;
    for (std::size_t k = from; k < to; ++k) {
        RawTriangle faded;
        const RawTriangle &tri = raw[k].draw < fades_.size() && fades_[raw[k].draw] != 0 ? (faded = fade(raw[k], batch_ordinal_[batch] + k, entry.fade), faded) : raw[k];
        if (&tri == &faded) fixed = false; // it changes from picture to picture, even where nothing moves
        if (tri.draw != current) {
            if (tri.draw >= group_of_.size() || tri.draw >= viewports_now.size()) continue;
            current = tri.draw;
            const std::uint32_t group = group_of_[current];
            draw = &draws[group_draw_[group]];
            if (draw->deform) {
                view = Columns4(view_t_[group].data());
                back = Columns4(draw->back.data());
                back_old = Columns4(draw->back_old.data());
            }
            m = Columns4(transforms_[group].data());
            vp = viewports_now[current];
            scale = lanes4(vp[0], vp[1], vp[2], 0.0f);
            centre = lanes4(vp[3], vp[4], vp[5], 0.0f);
            fixed = fixed && draw->kind == Draw::kFixed;
        }
        Lanes4 at[3]; // x, y, z and w, before the division
        const RawTriangle *was = nullptr;
        const DeformTriangle *points = nullptr;
        if (draw->deform) {
            const std::size_t index = batch_ordinal_[batch] + k - draw->new_first;
            if (index < draw->deform_count) points = &deform[draw->deform_at + index];
            else if (draw->old_first + index < old_tris_.size()) was = old_tris_[draw->old_first + index];
        }
        if (points != nullptr || was != nullptr) {
            // Both points in the model (worked out once a flip, most of them), blended, then on through this moment's eye and
            // projection.
            for (int i = 0; i < 3; ++i) {
                Lanes4 now_at, then_at;
                if (points != nullptr) {
                    now_at = load4(points->now[i]);
                    then_at = load4(points->then[i]);
                } else {
                    const float *p = tri.v[i].world, *w = was->v[i].world;
                    now_at = back.at(p[0], p[1], p[2]);
                    then_at = back_old.at(w[0], w[1], w[2]);
                }
                const Lanes4 model = then_at + (now_at - then_at) * t_;
                at[i] = view.at(model[0], model[1], model[2]);
            }
        } else {
            for (int i = 0; i < 3; ++i) at[i] = m.at(tri.v[i].world[0], tri.v[i].world[1], tri.v[i].world[2]);
        }
        bool all_in = true;
        for (const Lanes4 &p : at) all_in &= p[2] > -p[3] && p[3] > 0.0f;
        if (all_in) {
            // The common case: in front of the near plane; straight to the screen, or dropped past the guard band.
            Lanes4 on[3];
            float inv_w[3];
            bool outside = false;
            for (int i = 0; i < 3; ++i) {
                inv_w[i] = 1.0f / at[i][3];
                on[i] = at[i] * inv_w[i] * scale + centre;
                outside |= !band.holds(on[i][0], on[i][1]);
            }
            if (outside) {
                if (gpu::LeftOut::on()) left_out(at);
                continue;
            }
            for (int i = 0; i < 3; ++i) {
                ScreenVertex &g = out[count++];
                g.x = on[i][0] - vp[6];
                g.y = on[i][1] - vp[7];
                g.z = on[i][2];
                g.inv_w = inv_w[i];
                std::memcpy(&g.u, &tri.v[i].u, kLook); // u, v, the colours and the fog: one after the other in both
            }
            continue;
        }
        Clip in[3];
        for (int i = 0; i < 3; ++i) {
            const RawVertex &r = tri.v[i];
            Clip &c = in[i];
            c.x = at[i][0];
            c.y = at[i][1];
            c.z = at[i][2];
            c.w = at[i][3];
            c.r = &r;
            c.u = r.u;
            c.v = r.v;
            c.fog = r.fog;
            for (int ch = 0; ch < 4; ++ch) c.color[ch] = r.color[ch];
            for (int ch = 0; ch < 3; ++ch) c.spec[ch] = r.spec[ch];
        }
        const auto to_screen = [&](const Clip &c, ScreenVertex &g) {
            const float inv_w = c.w != 0.0f ? 1.0f / c.w : 1.0f;
            g.x = c.x * inv_w * vp[0] + vp[3] - vp[6];
            g.y = c.y * inv_w * vp[1] + vp[4] - vp[7];
            g.z = c.z * inv_w * vp[2] + vp[5];
            g.inv_w = inv_w > 0.0f ? inv_w : 1.0f;
            g.u = c.u;
            g.v = c.v;
            for (int k = 0; k < 4; ++k) g.color[k] = to_byte(c.color[k]);
            for (int k = 0; k < 3; ++k) g.spec[k] = to_byte(c.spec[k]);
            g.spec[3] = 0;
            g.fog = c.fog;
        };
        // The guard band, for the points in front of the near plane.
        bool any_clipped = false, outside = false;
        for (const Clip &c : in) {
            if (!(c.z > -c.w && c.w > 0.0f)) {
                any_clipped = true;
                continue;
            }
            const float inv_w = 1.0f / c.w;
            const float sx = c.x * inv_w * vp[0] + vp[3], sy = c.y * inv_w * vp[1] + vp[4];
            if (!band.holds(sx, sy)) {
                outside = true;
                break;
            }
        }
        if (outside) {
            if (gpu::LeftOut::on()) left_out(at);
            continue;
        }
        if (!any_clipped) {
            for (const Clip &c : in) to_screen(c, out[count++]);
            continue;
        }
        Clip poly[4];
        int n = 0;
        for (int i = 0; i < 3; ++i) {
            const Clip &p = in[i], &q = in[(i + 1) % 3];
            const float dp = p.z + p.w, dq = q.z + q.w;
            const bool pin = dp > 0.0f && p.w > 0.0f, qin = dq > 0.0f && q.w > 0.0f;
            if (pin) poly[n++] = p;
            if (pin != qin && dp != dq) {
                const Clip c = lerp(p, q, dp / (dp - dq));
                if (c.w <= 0.0f) continue;
                poly[n++] = c;
            }
        }
        if (n < 3) continue;
        ScreenVertex s[4]{};
        for (int i = 0; i < n; ++i) to_screen(poly[i], s[i]);
        out[count++] = s[0];
        out[count++] = s[1];
        out[count++] = s[2];
        if (n == 4) {
            out[count++] = s[0];
            out[count++] = s[2];
            out[count++] = s[3];
        }
    }
    return count;
}

void Replay::transform_group(std::size_t k, const Matrix &camera_t, float t, Matrix &transform, Matrix &view_t) const {
    const Draw &d = draws[group_draw_[k]];
    if (d.kind == Draw::kFixed) {
        transform = d.fixed;
        return;
    }
    Matrix eye_t;
    switch (d.kind) {
    case Draw::kStill: eye_t = d.own; break;
    case Draw::kFollow: eye_t = multiply(camera_t, d.own); break;
    default:
        if (d.rigid) {
            eye_t = follow_rigid(d.older_eye, d.motion, t);
            break;
        }
        eye_t = blend_affine(d.older_eye, d.own, t);
        if (camera_motion.valid) eye_t = multiply(camera_t, eye_t);
        break;
    }
    const Matrix projection_t =
        d.kind == Draw::kFollow ? d.projection_new : blend_linear(d.projection_old, d.projection_new, t);
    const Matrix vt = multiply(projection_t, eye_t);
    if (d.deform) view_t = vt;
    transform = multiply(vt, d.back);
}

Matrix Replay::place_at(float t) {
    t_ = t;
    // The camera's motion this far, once; then each group's transform, then the triangles, in even shares.
    const Matrix camera_t = rigid_at(camera_motion, t);
    transforms_.resize(group_draw_.size());
    view_t_.resize(group_draw_.size());
    const auto transform_draws = [&](std::size_t from, std::size_t to) {
        for (std::size_t k = from; k < to; ++k) transform_group(k, camera_t, t, transforms_[k], view_t_[k]);
    };
    const auto place_chunks = [&](std::size_t from, std::size_t to) {
        for (std::size_t k = from; k < to; ++k) {
            // A chunk of fixed draws only (scenery while the camera stands still) is the same at every moment: placed
            // once a flip. (A fixed draw neither moves nor deforms: its transform does not depend on t.)
            if (chunk_fixed_[k] != 0) continue;
            const Chunk &c = chunks[k];
            if (c.leaving && t >= 1.0f) { // gone
                chunk_count[k] = 0;
                continue;
            }
            bool fixed = true;
            BatchView entry = now_[c.batch];
            if (c.leaving) entry.raw = &leaving_tris_;
            chunk_count[k] = place_batch(c.batch, entry, c.from, c.to, chunk_out[k].data(), fixed);
            chunk_fixed_[k] = fixed ? 1 : 0;
        }
    };
    in_shares(tasks_, group_draw_.size(), 512, transform_draws);
    in_shares(tasks_, chunks.size(), 1, place_chunks);
    if (gpu::LeftOut::on()) left_out_.picture_done();
    return camera_t;
}

bool Replay::scene_motion(float t, Matrix &at, Matrix &whole, Matrix *projection) const {
    const Matrix camera_t = rigid_at(camera_motion, t);
    std::vector<std::uint32_t> &voters = scene_voters_;
    if (!scene_voters_found_) {
        voters.clear();
        for (const std::uint32_t n : needed) {
            // Not an effect of the game's effects' layers: a monster's stream of fire, bigger than any piece of the ground,
            // outvoted it and every shadow of the zone shook with the fire in the in-between pictures.
            const std::uint32_t layer = summaries_before[n].layer;
            const bool effect = layer != gpu::DrawInfo::kNoLayer && layer >= 6u;
            if (!summaries_before[n].skinned && !effect && n < new_count.size() && new_count[n] != 0) voters.push_back(n);
        }
        const std::size_t most = std::min<std::size_t>(voters.size(), 48u);
        std::partial_sort(voters.begin(), voters.begin() + static_cast<std::ptrdiff_t>(most), voters.end(),
                          [&](std::uint32_t x, std::uint32_t y) { return new_count[x] > new_count[y]; });
        voters.resize(most);
        scene_voters_found_ = true;
    }
    const std::size_t count = voters.size();
    struct Vote {
        Matrix at, whole, projection;
        std::size_t weight;
        bool ok;
    };
    std::vector<Vote> votes(count);
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint32_t n = voters[i];
        if (n >= group_of_.size()) continue;
        const Draw &d = draws[group_draw_[group_of_[n]]];
        const DrawSummary &summary = summaries_before[n];
        const Matrix eye = multiply(summary.view, summary.world);
        Matrix eye_t = eye, eye_inverse{}, older_inverse{};
        if (d.kind == Draw::kFollow) eye_t = multiply(camera_t, d.own);
        if (d.kind == Draw::kBlend) { // as transform_group draws it: scenery on its own arc, whatever camera the votes found
            eye_t = d.rigid ? follow_rigid(d.older_eye, d.motion, t) : blend_affine(d.older_eye, d.own, t);
            if (!d.rigid && camera_motion.valid) eye_t = multiply(camera_t, eye_t);
        }
        Vote &v = votes[i];
        v.weight = new_count[n];
        v.ok = affine_inverse(eye, eye_inverse);
        if (!v.ok) continue;
        v.at = multiply(eye_t, eye_inverse);
        v.whole = multiply(eye, eye_inverse);
        if (d.kind == Draw::kFollow) v.whole = rigid_at(camera_motion, 1.0f);
        if (d.kind == Draw::kBlend && affine_inverse(d.older_eye, older_inverse)) v.whole = multiply(eye, older_inverse);
        // As place_at draws it.
        v.projection = d.kind == Draw::kFixed || d.kind == Draw::kFollow ? d.projection_new
                                                                         : blend_linear(d.projection_old, d.projection_new, t);
    }
    const auto same = [](const Matrix &p, const Matrix &q) {
        static constexpr float probes[3][3] = {{0, 0, -500}, {1000, 0, -3000}, {0, 1000, -3000}};
        for (const auto &o : probes) {
            float gap = 0.0f;
            for (std::size_t k = 0; k < 3; ++k) {
                const float x = p[k] * o[0] + p[4 + k] * o[1] + p[8 + k] * o[2] + p[12 + k];
                const float y = q[k] * o[0] + q[4 + k] * o[1] + q[8 + k] * o[2] + q[12 + k];
                gap += (x - y) * (x - y);
            }
            if (gap > 9.0f) return false;
        }
        return true;
    };
    std::size_t best_weight = 0;
    bool moved = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (!votes[i].ok) continue;
        std::size_t weight = 0;
        for (std::size_t j = 0; j < count; ++j) {
            if (votes[j].ok && same(votes[i].at, votes[j].at)) weight += votes[j].weight;
        }
        if (weight > best_weight) {
            best_weight = weight;
            at = votes[i].at;
            whole = votes[i].whole;
            if (projection != nullptr) *projection = votes[i].projection;
            moved = true;
        }
    }
    return moved;
}

void Replay::match(std::uint32_t shown) {
    match_begin(shown);
    match_end();
}

void Replay::match_begin(std::uint32_t shown) {
    mark_eligible(recording, shown);
    ready = false;
    prepared = false;
    scene_voters_found_ = false;
    had_before_ = !summaries_before.empty();
    // The lists change places rather than move, so that recording the next flip reuses the memory of one before it
    // instead of growing a new list draw by draw: the flip shown is summaries_before, the one before it older.
    older.swap(summaries_before);
    older_viewports_.swap(viewports_now);
    viewports_now.swap(recording_viewports);
    recording_viewports.clear();
    summaries_before.swap(recording);
    recording.clear();
}

void Replay::match_end() {
    static const bool log = std::getenv("MHF_INTERP_V2_LOG") != nullptr;
    MatchTotals &totals = totals_;
    if (had_before_) {
        const auto t0 = std::chrono::steady_clock::now();
        const Matching &m = matcher.match(older, summaries_before, cut_thresholds);
        if (enabled) {
            older_of.assign(summaries_before.size(), -1);
            for (std::size_t i = 0; i < m.newer_of.size(); ++i) {
                if (m.newer_of[i] >= 0) older_of[static_cast<std::size_t>(m.newer_of[i])] = static_cast<std::int32_t>(i);
            }
            camera_motion = m.camera_found ? rigid_motion(m.camera) : RigidMotion{};
            ready = m.cut == nullptr;
        }
        refused_ = m.refused;
        static const bool effects = std::getenv("MHF_EFFECT_LOG") != nullptr;
        if (effects) {
            followed_ = m.followed;
            followed_motion_ = m.max_followed_motion;
            effect_turn_ = m.max_effect_turn;
            reordered_ = m.reordered;
            if (m.cut != nullptr) {
                std::fprintf(stderr, "[effects %llu] not blended: %s (%u draws matched, of %u before and %u now, camera turned %.1f deg, moved %.0f units)\n",
                             static_cast<unsigned long long>(flip_label), m.cut, m.matched, m.eligible_older, m.eligible_newer,
                             static_cast<double>(m.camera_angle_degrees), static_cast<double>(m.camera_distance));
            }
        }
        if (log) {
            totals.us += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            ++totals.flips;
            totals.eligible += m.eligible_newer;
            totals.matched += m.matched;
            totals.repaired += m.repaired;
            totals.rejected += m.rejected;
            totals.max_rejected = std::max(totals.max_rejected, m.max_rejected_motion);
            totals.max_own = std::max(totals.max_own, m.max_own_motion);
            totals.crowded += m.too_many_instances;
            totals.objects += m.objects;
            totals.votes += m.camera_votes;
            totals.voters += m.camera_voters;
            totals.sum_angle += m.camera_angle_degrees;
            if (m.camera_off_crowd) ++totals.off_crowd;
            totals.crowd_votes += m.crowd_votes;
            totals.camera_crowd_votes += m.camera_crowd_votes;
            totals.crowd_voters += m.crowd_voters;
            if (m.continued) ++totals.continued;
            if (m.cut != nullptr) {
                ++totals.cuts;
                ++totals.why[m.cut];
            }
            if (m.camera_found) {
                totals.max_angle = std::max(totals.max_angle, m.camera_angle_degrees);
                totals.max_distance = std::max(totals.max_distance, m.camera_distance);
            }
        }
    } else {
        refused_.clear();
        matcher.forget_motion();
    }
    if (!log || std::chrono::steady_clock::now() - totals.start < std::chrono::seconds(1) || totals.flips == 0) return;
    std::string why;
    for (const auto &[reason, count] : totals.why) why += " " + reason + " x" + std::to_string(count);
    std::fprintf(stderr, "[interp2] %u flips: %.0f eligible draws, %.1f%% matched, %llu instances repaired (%llu meshes over the cap), %llu rejected, "
                         "%.0f objects, camera votes %.0f%%, turn %.2f deg on average and up to %.1f deg, up to %.1f units, "
                         "%u continued, %u cuts%s, matching %.0f us a flip\n",
                 totals.flips, static_cast<double>(totals.eligible) / totals.flips,
                 totals.eligible != 0 ? 100.0 * static_cast<double>(totals.matched) / static_cast<double>(totals.eligible) : 0.0,
                 static_cast<unsigned long long>(totals.repaired), static_cast<unsigned long long>(totals.crowded),
                 static_cast<unsigned long long>(totals.rejected), static_cast<double>(totals.objects) / totals.flips,
                 totals.voters != 0 ? 100.0 * static_cast<double>(totals.votes) / static_cast<double>(totals.voters) : 0.0,
                 static_cast<double>(totals.sum_angle) / totals.flips, static_cast<double>(totals.max_angle),
                 static_cast<double>(totals.max_distance), totals.continued, totals.cuts,
                 why.c_str(), totals.us / totals.flips);
    // Whether the camera chosen is the motion most objects share (scenery standing still), or another one (the
    // hunter's, a monster's): the second shakes the scenery.
    std::fprintf(stderr, "[interp2]   camera off the crowd in %u of %u flips; objects agreeing: %.1f%% with the camera, %.1f%% with the crowd's\n",
                 totals.off_crowd, totals.flips,
                 totals.crowd_voters != 0 ? 100.0 * static_cast<double>(totals.camera_crowd_votes) / static_cast<double>(totals.crowd_voters) : 0.0,
                 totals.crowd_voters != 0 ? 100.0 * static_cast<double>(totals.crowd_votes) / static_cast<double>(totals.crowd_voters) : 0.0);
    if (judder_.flips != 0) {
        Judder &j = judder_;
        static const char *const names[8] = {"deformed", "refused", "other-count", "scenery-arc", "blended", "still", "follow", "fixed"};
        std::string line;
        char buf[160];
        for (int w = 0; w < 8; ++w) {
            if (j.moving[w] == 0) continue;
            std::snprintf(buf, sizeof buf, " %s %.0f/flip (%llu moving, %llu jumping)", names[w], j.px[w] / j.flips,
                          static_cast<unsigned long long>(j.moving[w]), static_cast<unsigned long long>(j.jumping[w]));
            line += buf;
        }
        std::fprintf(stderr, "[judder] %u flips:%s; unique meshes still then moving: %llu\n", j.flips, line.c_str(),
                     static_cast<unsigned long long>(j.still_then_moving));
        std::vector<std::pair<std::uint64_t, std::pair<double, std::uint32_t>>> worst(j.worst.begin(), j.worst.end());
        std::sort(worst.begin(), worst.end(), [](const auto &a, const auto &b) { return a.second.first > b.second.first; });
        line.clear();
        for (std::size_t i = 0; i < worst.size() && i < 8; ++i) {
            std::snprintf(buf, sizeof buf, " %016llx:%s:%.0f", static_cast<unsigned long long>(worst[i].first),
                          names[worst[i].second.second], worst[i].second.first / j.flips);
            line += buf;
        }
        std::fprintf(stderr, "[judder]   worst meshes (px/flip):%s\n", line.c_str());
        if (!j.top.empty()) std::fprintf(stderr, "[judder]   largest jump %.1f px: %s\n", j.top_jump, j.top.c_str());
        std::fprintf(stderr, "[judder]   skinned without a partner: %llu of a mesh drawn before, %llu of a new one (%s)\n",
                     static_cast<unsigned long long>(j.lone_same_key), static_cast<unsigned long long>(j.lone_new_key),
                     j.lone_example.c_str());
        const auto last = std::move(j.last_move);
        j = Judder{};
        j.last_move = last;
    }
    std::fprintf(stderr, "[interp2]   own motion: kept up to %.0f, rejected up to %.0f\n", totals.max_own, totals.max_rejected);
    std::uint64_t skinned[4];
    for (int i = 0; i < 4; ++i) skinned[i] = skinned_[i].exchange(0, std::memory_order_relaxed);
    std::fprintf(stderr, "[interp2]   skinned draws: %llu deformed, %llu without a partner, %llu with another count, %llu refused\n",
                 static_cast<unsigned long long>(skinned[3]), static_cast<unsigned long long>(skinned[0]),
                 static_cast<unsigned long long>(skinned[1]), static_cast<unsigned long long>(skinned[2]));
    totals = MatchTotals{};
}

float Pacing::phase_at(std::chrono::steady_clock::time_point when) const {
    double elapsed = std::chrono::duration<double>(when - start).count();
    const double whole = std::chrono::duration<double>(interval).count();
    const double share = std::chrono::duration<double>(step).count();
    if (whole <= 0.0 || share <= 0.0) return 1.0f;
    // A picture always sits exactly on the slot nearest to the moment it is drawn: steady motion moves in whole shares
    // of a flip's move, also when a busy GE made it late (it is shown at its slot instead of being dropped).
    elapsed = std::round(elapsed / share) * share;
    return static_cast<float>(std::clamp((elapsed + share) / whole, 0.0, 1.0));
}

void Pacing::anchor(std::chrono::steady_clock::time_point now) {
    if (anchored) return;
    anchored = true;
    if (now <= start) return;
    const auto shift = std::min<std::chrono::steady_clock::duration>(now - start, step * 3 / 4);
    start += shift;
    next_due += shift;
}

void Pacing::schedule_next(std::chrono::steady_clock::time_point now) {
    const auto final_due = start + interval - step;
    const double slots = std::chrono::duration<double>(now - start).count() / std::chrono::duration<double>(step).count();
    const std::chrono::steady_clock::time_point next_slot =
        start + step * static_cast<std::chrono::steady_clock::rep>(std::floor(slots + 0.5) + 1.0);
    next_due = std::min(std::max(next_slot, now), final_due);
}

int affordable_factor(int factor, int current, double cost_ms, double interval_ms, double budget) {
    if (factor <= 1 || cost_ms <= 0.0 || interval_ms <= 0.0) return std::max(factor, 1);
    for (int k = factor; k > 1; --k) {
        if (factor % k != 0) continue;
        const double headroom = k > current ? 1.2 : 1.0;
        if (static_cast<double>(k - 1) * cost_ms * headroom <= budget * interval_ms) return k;
    }
    return 1;
}

bool LateFlips::late(double gap_ms, int factor, bool all_made) {
    constexpr double late_ms = 35.5, pause_ms = 200.0; // the game's two blanks are 33.4; a loading screen says nothing
    constexpr double blank_late_ms = 50.1;             // one blank late, the most a single flip counts for
    constexpr int first_hold = 150, calm_enough = 450;
    resting_ = hold_ > 0;
    if (factor <= 2 && hold_ == 0) {
        gap_ = short_ = 0.0;
        return false;
    }
    if (hold_ > 0) {
        if (--hold_ == 0) gap_ = short_ = 0.0, calm_ = 0;
        return false;
    }
    // A single long gap (a zone loading, a hitch) is no pace: it counts as one late flip. Only flips late again and again do.
    if (gap_ms < pause_ms) gap_ = (gap_ <= 0.0 ? 33.4 : gap_) * 0.97 + std::min(gap_ms, blank_late_ms) * 0.03;
    if (gap_ms < pause_ms) short_ = short_ * 0.97 + (all_made ? 0.0 : 0.03);
    if (gap_ > late_ms || short_ > 0.4) return true;
    if (++calm_ >= calm_enough) next_hold_ = first_hold;
    return false;
}

int LateFlips::hold(int factor) {
    constexpr int longest_hold = 900;
    static const bool log = std::getenv("MHF_PLAN_LOG") != nullptr;
    if (log) std::fprintf(stderr, "[plan] half the pictures for %d flips: gap %.1f ms, not all made %.0f %%, calm for %d\n", next_hold_, gap_, short_ * 100.0, calm_);
    hold_ = next_hold_;
    next_hold_ = std::min(next_hold_ * 2, longest_hold);
    return std::min(factor, 2);
}

void InterpolationLog::flip(int factor, const FramePacingTotals &totals, std::uint64_t shown, std::chrono::steady_clock::time_point now,
                            PictureCost &cost) {
    if (on_ && (totals[PacingEvent::Scheduled] + totals[PacingEvent::EmptyTape] +
                totals[PacingEvent::CopyOrSelfSample] + totals[PacingEvent::TooFast] +
                totals[PacingEvent::LongGap] + totals[PacingEvent::NoPrevious] +
                totals[PacingEvent::ChangedSprites]) % 120 == 0) {
        std::fprintf(stderr,
                     "[interp] x%d: interpolated %llu, skipped: first %llu, copy %llu, timing %llu, shape %llu, "
                     "menus %llu; pictures on screen %.0f per second\n",
                     factor, static_cast<unsigned long long>(totals[PacingEvent::Scheduled]),
                     static_cast<unsigned long long>(totals[PacingEvent::NoPrevious]),
                     static_cast<unsigned long long>(totals[PacingEvent::CopyOrSelfSample]),
                     static_cast<unsigned long long>(totals[PacingEvent::TooFast] + totals[PacingEvent::LongGap]),
                     static_cast<unsigned long long>(totals[PacingEvent::EmptyTape]),
                     static_cast<unsigned long long>(totals[PacingEvent::ChangedSprites]),
                     time_ == std::chrono::steady_clock::time_point{}
                         ? 0.0
                         : static_cast<double>(shown - shown_) /
                               std::chrono::duration<double>(now - time_).count());
        shown_ = shown;
        time_ = now;
        if (cost.shows > 0) {
            const double s = static_cast<double>(cost.shows);
            std::fprintf(stderr, "[interp] each picture put on the window: %.2f ms in total, %.2f ms of it in the buffer swap\n",
                         cost.show_us / s / 1000.0, cost.swap_us / s / 1000.0);
        }
        if (cost.pictures > 0) {
            const double n = static_cast<double>(cost.pictures);
            std::fprintf(stderr,
                         "[interp] per in-between picture: calc %.2f ms, upload %.2f ms, state %.2f ms, draw calls %.2f ms "
                         "(%.0f batches, %.0f vertices)\n",
                         cost.calc_us / n / 1000.0, cost.upload_us / n / 1000.0, cost.state_us / n / 1000.0,
                         cost.draw_us / n / 1000.0, static_cast<double>(cost.batches) / n,
                         static_cast<double>(cost.vertices) / n);
            if (cost.replay_us > 0.0) std::fprintf(stderr, "[interp] of the calc: %.2f ms making the 3D again\n", cost.replay_us / n / 1000.0);
            cost = {};
        }
    }
}

} // namespace mhf::psp::interpolation
