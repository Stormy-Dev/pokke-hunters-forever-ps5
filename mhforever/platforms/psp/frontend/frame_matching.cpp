// Ported from Yakumo (TeamGDB/Yakumo, profiles/mhp3rd/host/gpu/frame_interpolation.cpp), MIT licence:
// Copyright (c) 2026 PSPRecomp contributors, Copyright (c) 2026 Yakumo contributors. See THIRD_PARTY.md. The matching,
// the camera, the cut thresholds and the blends are theirs; what a draw is comes from our GE (gpu::DrawInfo).

#include "frame_matching.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace mhf::psp::interpolation {
namespace {

constexpr float kPi = 3.14159265358979f;

float length3(const float *v) noexcept {
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

float distance_squared(const Matrix &camera, const DrawSummary &from, const DrawSummary &to, bool use_geometry = true) noexcept;

} // namespace

Matrix identity() noexcept {
    Matrix m{};
    m[0] = m[5] = m[10] = m[15] = 1.0f;
    return m;
}

Matrix from_4x3(const std::array<float, 12> &m) noexcept {
    Matrix out{};
    for (std::size_t column = 0; column < 4u; ++column) {
        for (std::size_t row = 0; row < 3u; ++row) out[column * 4u + row] = m[column * 3u + row];
    }
    out[15] = 1.0f;
    return out;
}

DrawSummary summarize(const gpu::DrawInfo &call) {
    DrawSummary draw{};
    draw.vertex_address = call.vertex_address;
    draw.index_address = call.index_address;
    draw.vertex_type = call.vertex_type;
    draw.texture_address = call.texture_address;
    draw.count = call.count;
    draw.primitive = call.primitive;
    draw.target = call.target;
    draw.layer = call.layer;
    draw.world = from_4x3(call.world);
    draw.view = from_4x3(call.view);
    draw.projection = call.projection;
    draw.eye = multiply(draw.view, draw.world);
    draw.perspective = !call.through && !call.clear && !is_orthographic(draw.projection);
    // Vertex type bits 9..10 give the weight format: the vertices are blended by bone matrices.
    draw.skinned = ((call.vertex_type >> 9u) & 3u) != 0u && !call.through;
    draw.key_hash = Matcher::hash_of(draw);
    draw.eye_translation = Matcher::eye_translation_of(draw);
    return draw;
}

void rescale(DrawSummary &draw, float scale) noexcept {
    for (std::size_t k = 12; k < 15; ++k) {
        draw.world[k] *= scale;
        draw.view[k] *= scale;
    }
    for (std::size_t k = 0; k < 12; ++k) draw.projection[k] /= scale;
    for (float &v : draw.eye_translation) v *= scale;
}

void mark_eligible(std::vector<DrawSummary> &draws, std::uint32_t displayed) noexcept {
    for (DrawSummary &draw : draws) draw.eligible = draw.perspective && draw.target == displayed;
}

bool is_orthographic(const Matrix &projection) noexcept {
    // A perspective projection copies -z into w: row 3 is (0, 0, -1, 0).
    return std::fabs(projection[11]) < 1e-6f;
}

namespace {

std::uint64_t hash_key(std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d, std::uint32_t e,
                       std::uint8_t primitive) noexcept {
    std::uint64_t hash = 1469598103934665603ull;
    const auto mix = [&](std::uint32_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    for (const std::uint32_t value : {a, b, c, d, e, std::uint32_t{primitive}}) mix(value);
    return hash;
}

// Whether the draw's points lie in a plane along the world's axes (its box at most 1% as thick as it is wide): a sprite,
// a bolt, a puff of dust.
bool flat(const DrawSummary &d) noexcept {
    if (d.world_points == 0u) return false;
    const float x = d.world_high[0] - d.world_low[0], y = d.world_high[1] - d.world_low[1], z = d.world_high[2] - d.world_low[2];
    const float wide = std::max({x, y, z});
    return wide > 0.0f && std::min({x, y, z}) <= 0.01f * wide;
}
bool flat_effect(const DrawSummary &d) noexcept { return !d.skinned && flat(d); }
// How the axes of a draw's model stand in eye space, each one long; `camera`, when given, takes them on into the next frame's.
std::array<std::array<float, 3>, 3> axes_of(const DrawSummary &d, const Matrix *camera) noexcept {
    std::array<std::array<float, 3>, 3> axes{};
    for (std::size_t a = 0; a < 3u; ++a) {
        const float *in = d.eye.data() + 4u * a;
        for (std::size_t k = 0; k < 3u; ++k)
            axes[a][k] = camera == nullptr ? in[k] : (*camera)[k] * in[0] + (*camera)[4u + k] * in[1] + (*camera)[8u + k] * in[2];
        const float length = length3(axes[a].data());
        for (float &v : axes[a]) v = length > 1e-12f ? v / length : 0.0f;
    }
    return axes;
}
std::array<float, 3> box_of(const DrawSummary &d) noexcept {
    return {d.world_high[0] - d.world_low[0], d.world_high[1] - d.world_low[1], d.world_high[2] - d.world_low[2]};
}
float size_of(const DrawSummary &d) noexcept {
    const std::array<float, 3> box = box_of(d);
    return std::max({box[0], box[1], box[2]});
}
} // namespace

std::uint64_t Matcher::hash_of(const DrawSummary &draw) noexcept {
    const Key k = key_of(draw);
    return hash_key(k.vertex_address, k.index_address, k.vertex_type, k.texture_address, k.count, k.primitive);
}

std::array<float, 3> Matcher::eye_translation_of(const DrawSummary &draw) noexcept {
    // Column 3 of multiply(view, world), term for term as multiply() sums it.
    std::array<float, 3> column{};
    for (std::uint32_t row = 0; row < 3u; ++row) {
        float sum = 0.0f;
        for (std::uint32_t k = 0; k < 4u; ++k) sum += draw.view[k * 4u + row] * draw.world[12u + k];
        column[row] = sum;
    }
    return column;
}

Matcher::Key Matcher::key_of(const DrawSummary &draw) noexcept {
    return Key{draw.vertex_address, draw.index_address, draw.vertex_type, draw.texture_address, draw.count,
        static_cast<std::uint8_t>(draw.primitive)};
}

const Matching &Matcher::match(
    const std::vector<DrawSummary> &older, const std::vector<DrawSummary> &newer, const CutThresholds &thresholds) {
    Matching &out = result_;
    // The vector keeps its capacity from one frame to the next.
    std::vector<std::int32_t> newer_of = std::move(out.newer_of);
    out = Matching{};
    out.newer_of = std::move(newer_of);
    out.newer_of.assign(older.size(), -1);
    if (moved_.size() != older.size()) moved_.assign(older.size(), Moved{});
    moved_now_.assign(newer.size(), Moved{});

    // The newer frame's eligible draws by key, in an open-addressed table
    // rebuilt each frame: each key's draws are chained in drawing order, and
    // the chain's cursor hands them to the older frame's draws of that key
    // one after another.
    std::size_t eligible = 0u;
    for (const DrawSummary &draw : newer) eligible += draw.eligible ? 1u : 0u;
    std::size_t capacity = 64u;
    while (capacity < eligible * 2u) capacity *= 2u;
    slots_.assign(capacity, Slot{});
    next_.assign(newer.size(), -1);
    const std::size_t mask = capacity - 1u;
    const auto slot_for = [&](const Key &key, const DrawSummary &draw) -> Slot & {
        // The hash's high bits: FNV-1a's low bits come from the low bits of the addresses alone, which alignment makes
        // alike, and the draws then crowded into a few runs of slots.
        std::size_t at = static_cast<std::size_t>((draw.key_hash * 0x9E3779B97F4A7C15ull) >> 32u) & mask;
        while (slots_[at].first >= 0 && !(slots_[at].key == key)) at = (at + 1u) & mask;
        return slots_[at];
    };
    for (std::size_t i = 0; i < newer.size(); ++i) {
        if (!newer[i].eligible) continue;
        ++out.eligible_newer;
        const Key key = key_of(newer[i]);
        Slot &slot = slot_for(key, newer[i]);
        const auto index = static_cast<std::int32_t>(i);
        if (slot.first < 0) {
            slot.key = key;
            slot.first = slot.cursor = index;
        } else {
            next_[static_cast<std::size_t>(slot.last)] = index;
        }
        slot.last = index;
        ++slot.newer_count;
    }
    older_slot_.assign(older.size(), -1);
    older_next_.assign(older.size(), -1);
    for (std::size_t i = 0; i < older.size(); ++i) {
        if (!older[i].eligible) continue;
        ++out.eligible_older;
        Slot &slot = slot_for(key_of(older[i]), older[i]);
        if (slot.first < 0) continue;
        const auto index = static_cast<std::int32_t>(i);
        older_slot_[i] = static_cast<std::int32_t>(&slot - slots_.data());
        if (slot.older_first < 0)
            slot.older_first = index;
        else
            older_next_[static_cast<std::size_t>(slot.older_last)] = index;
        slot.older_last = index;
        ++slot.older_count;
        if (slot.cursor < 0) continue;
        out.newer_of[i] = slot.cursor;
        slot.cursor = next_[static_cast<std::size_t>(slot.cursor)];
        ++out.matched;
    }

    // How the camera moved: the game keeps the view matrix almost fixed and puts the camera into every world matrix,
    // so the camera shows in how each matched draw moved in eye space (view times world). Yakumo takes the median turn
    // of the pairs; MHFU draws its ground as one mesh many times, and those draws, paired in drawing order before
    // pair_nearest_instances, all turn alike but many are shifted, so the median could be one of them. As pokke does
    // (theguyser/pokke, profiles/mhp2g/host/gpu/frame_interpolation.cpp, MIT): the candidates are the motions of
    // meshes drawn once in both frames (they pair for certain) when there are enough, else of all pairs, plus no
    // motion at all; every object (one pair of eye matrices) votes for each candidate that moves points in front of
    // the eye where its own motion does, with as many votes as it has pairs of draws; the most votes win and, with as
    // many, the one nearest the previous camera's motion (a camera does not stop and start between two frames), else
    // the smaller one.
    const auto eye = [](const DrawSummary &d) -> const Matrix & { return d.eye; };
    const auto single = [&](std::size_t i) {
        const std::int32_t at = older_slot_[i];
        return at >= 0 && slots_[static_cast<std::size_t>(at)].newer_count == 1u &&
               slots_[static_cast<std::size_t>(at)].older_count == 1u;
    };
    // An object is one pair of eye matrices, however many draws share it (a character or a piece of ground is drawn
    // in many pieces under one matrix): each is asked once, so the cost follows the objects, not the draws. Its vote
    // weighs the square root of its pairs of draws: a town drawn as a few objects of thousands of draws outweighs the
    // walking hunters and the hunter's own pieces, which with one vote each could choose a camera that moves the town off
    // its path; and no single object outweighs a room of them. In a house or the village cave one object of 1144 draws
    // (stuck to the view outdoors) moves its own way, and counting every draw it outvoted the room's 967 in four objects.
    std::vector<Object> &objects = objects_;
    objects.clear();
    std::size_t pairs = 0;
    {
        constexpr std::int32_t kUnseen = -2, kNoInverse = -1;
        // Frame pairs with many draws can still share just a handful of transforms.
        // Search those on the stack before creating a hash table for denser scenes.
        std::array<SeenObject, 32> small{};
        std::size_t small_size = 0;
        std::vector<SeenObject> &seen = seen_;
        seen.clear();
        const auto object_slot_for = [&](std::uint64_t hash) -> SeenObject & {
            const std::size_t object_mask = seen.size() - 1u;
            std::size_t slot = static_cast<std::size_t>(hash ^ (hash >> 32u)) & object_mask;
            while (seen[slot].index != kUnseen && seen[slot].hash != hash) slot = (slot + 1u) & object_mask;
            return seen[slot];
        };
        const auto find_or_insert = [&](std::uint64_t hash) -> SeenObject & {
            if (seen.empty()) {
                for (std::size_t i = 0; i < small_size; ++i) {
                    if (small[i].hash == hash) return small[i];
                }
                if (small_size < small.size()) return small[small_size++] = {hash, kUnseen};

                // One new hash per matched draw at most, so the table cannot fill past half capacity.
                seen.assign(std::bit_ceil(std::size_t{out.matched} * 2u), SeenObject{0, kUnseen});
                for (const auto &entry : small) object_slot_for(entry.hash) = entry;
            }
            return object_slot_for(hash);
        };
        // The pieces of one object follow one another: a pair with the same two matrices as the pair before is that
        // object again (the same hash, the same entry), without hashing 32 floats one after another.
        const Matrix *last_before = nullptr, *last_after = nullptr;
        std::int32_t last_index = kUnseen;
        const auto same = [](const Matrix &a, const Matrix &b) { return std::memcmp(a.data(), b.data(), sizeof(Matrix)) == 0; };
        for (std::size_t i = 0; i < older.size(); ++i) {
            if (out.newer_of[i] < 0) continue;
            ++pairs;
            const DrawSummary &to = newer[static_cast<std::size_t>(out.newer_of[i])];
            const Matrix &before = eye(older[i]), &after = eye(to);
            if (last_before != nullptr && same(before, *last_before) && same(after, *last_after)) {
                if (last_index >= 0) objects[static_cast<std::size_t>(last_index)].draws += to.commands;
                continue;
            }
            last_before = &before;
            last_after = &after;
            std::uint64_t h = 1469598103934665603ull;
            for (const Matrix *m : {&before, &after}) {
                for (const float f : *m) h = (h ^ std::bit_cast<std::uint32_t>(f)) * 1099511628211ull;
            }
            SeenObject &entry = find_or_insert(h);
            if (entry.index != kUnseen) {
                last_index = entry.index;
                if (entry.index >= 0) objects[static_cast<std::size_t>(entry.index)].draws += to.commands;
                continue;
            }
            entry = {h, kNoInverse};
            last_index = kNoInverse;
            Matrix before_inverse{};
            if (!affine_inverse(before, before_inverse)) continue;
            entry.index = last_index = static_cast<std::int32_t>(objects.size());
            objects.push_back({multiply(after, before_inverse), single(i), to.commands});
        }
    }
    // Objects drawn once in both frames pair for certain; the instances of a mesh drawn many times (MHFU's ground) are
    // paired in drawing order at this point, and when the game draws another piece first they are all shifted alike,
    // a crowd agreeing on a wrong motion. So the candidates and the voters are the objects drawn once when there are
    // enough of them (else every object), plus no motion at all and the change of the view matrix (where a game keeps
    // its camera's turn).
    using Probe = std::array<float, 3>;
    static constexpr ProbePositions kProbes{{{0, 0, -150}, {-200, 0, -400}, {200, 0, -400},
                                            {0, -150, -300}, {0, 150, -800}}};
    static const auto tolerances = [] {
        std::array<float, kProbes.size()> values{};
        for (std::size_t i = 0; i < kProbes.size(); ++i) values[i] = 0.5f + 0.002f * length3(kProbes[i].data());
        return values;
    }();
    const auto project_probes = [](const Matrix &m) {
        ProbePositions positions{};
        for (std::size_t i = 0; i < kProbes.size(); ++i) {
            const Probe &p = kProbes[i];
            positions[i] = {m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12],
                            m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13],
                            m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14]};
        }
        return positions;
    };
    const auto apart = [](const Probe &a, const Probe &b) {
        const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    const auto agree = [&](const ProbePositions &candidate, const ProbePositions &voter) {
        for (std::size_t i = 0; i < kProbes.size(); ++i) {
            if (apart(candidate[i], voter[i]) > tolerances[i]) return false;
        }
        return true;
    };

    // Each motion projects the same probes for every comparison. Project it once before counting votes.
    std::vector<Matrix> &candidates = motions_;
    std::vector<Voter> &voters = voters_;
    candidates.clear();
    voters.clear();
    {
        std::vector<const Object *> &singles = singles_, &all = all_;
        singles.clear();
        all.clear();
        for (const Object &o : objects) {
            all.push_back(&o);
            if (o.single) singles.push_back(&o);
        }
        const std::vector<const Object *> &trusted = singles.size() >= 3u ? singles : all;
        for (std::size_t k = 0, step = std::max<std::size_t>(1u, trusted.size() / 63u); k < trusted.size(); k += step) {
            candidates.push_back(trusted[k]->motion);
        }
        candidates.push_back(identity());
        for (std::size_t i = 0; i < older.size(); ++i) {
            if (out.newer_of[i] < 0) continue;
            Matrix view_inverse{};
            if (affine_inverse(older[i].view, view_inverse)) {
                candidates.push_back(multiply(newer[static_cast<std::size_t>(out.newer_of[i])].view, view_inverse));
            }
            break;
        }
        for (std::size_t k = 0, step = std::max<std::size_t>(1u, trusted.size() / 512u); k < trusted.size(); k += step) {
            const auto weight = static_cast<std::uint32_t>(std::lround(std::sqrt(static_cast<double>(trusted[k]->draws))));
            voters.push_back({project_probes(trusted[k]->motion), std::max(weight, 1u)});
        }
        out.objects = static_cast<std::uint32_t>(objects.size());
    }
    if (pairs != 0u && !voters.empty()) {
        const ProbePositions previous = has_previous_camera_ ? project_probes(previous_camera_) : ProbePositions{};
        const Matrix *best = nullptr;
        std::size_t best_votes = 0;
        float best_size = 0;
        for (const Matrix &candidate : candidates) {
            const ProbePositions projected = project_probes(candidate);
            std::size_t votes = 0;
            for (const Voter &voter : voters) {
                if (agree(projected, voter.probes)) votes += voter.votes;
            }
            float size = 0;
            if (has_previous_camera_) {
                for (std::size_t i = 0; i < kProbes.size(); ++i) size += apart(projected[i], previous[i]);
            } else {
                size = rotation_angle_degrees(identity(), candidate) +
                       std::sqrt(candidate[12] * candidate[12] + candidate[13] * candidate[13] + candidate[14] * candidate[14]);
            }
            if (best == nullptr || votes > best_votes || (votes == best_votes && size < best_size)) {
                best = &candidate;
                best_votes = votes;
                best_size = size;
            }
        }
        if (thresholds.diagnose) {
            // Every object asked (instances too): which candidate the crowd follows, and how many follow the chosen one.
            std::vector<ProbePositions> crowd_probes;
            const std::size_t step = std::max<std::size_t>(1u, objects.size() / 512u);
            for (std::size_t i = 0; i < objects.size(); i += step) crowd_probes.push_back(project_probes(objects[i].motion));
            const auto crowd = [&](const Matrix &candidate) {
                const ProbePositions projected = project_probes(candidate);
                return static_cast<std::uint32_t>(std::count_if(crowd_probes.begin(), crowd_probes.end(),
                    [&](const ProbePositions &voter) { return agree(projected, voter); }));
            };
            out.crowd_voters = static_cast<std::uint32_t>(crowd_probes.size());
            out.camera_crowd_votes = crowd(*best);
            out.crowd_votes = out.camera_crowd_votes;
            for (const Matrix &candidate : candidates) out.crowd_votes = std::max(out.crowd_votes, crowd(candidate));
            out.camera_off_crowd = out.crowd_votes > out.camera_crowd_votes;
        }
        out.camera_found = true;
        out.camera = *best;
        out.camera_votes = static_cast<std::uint32_t>(best_votes);
        out.camera_voters = 0;
        for (const Voter &voter : voters) out.camera_voters += voter.votes;
        out.camera_angle_degrees = rotation_angle_degrees(identity(), out.camera);
        out.camera_distance = std::sqrt(out.camera[12] * out.camera[12] + out.camera[13] * out.camera[13] +
                                        out.camera[14] * out.camera[14]);
        previous_camera_ = out.camera;
        has_previous_camera_ = true;
    }

    if (out.camera_found && thresholds.nearest_instances) pair_nearest_instances(older, newer, thresholds);

    std::uint32_t still_pairs = 0;
    // Each pair's own motion: where the camera's motion would have taken the
    // older draw against where the newer one is, in eye space.
    if (out.camera_found && thresholds.max_own_motion > 0.0f) {
        const Matrix &c = out.camera;
        for (std::size_t i = 0; i < older.size(); ++i) {
            const std::int32_t partner = out.newer_of[i];
            if (partner < 0) continue;
            const DrawSummary &from = older[i];
            const DrawSummary &to = newer[static_cast<std::size_t>(partner)];
            const Slot &slot = slots_[static_cast<std::size_t>(older_slot_[i])];
            const bool shared = slot.older_count > 1u || slot.newer_count > 1u;
            // Members of a herd can use one world matrix. Judge a shared skinned mesh by the same
            // camera-compensated geometry that selected its nearest partner.
            const float distance = std::sqrt(distance_squared(c, from, to, shared && from.skinned && to.skinned));
            float limit = thresholds.max_own_motion;
            if (shared && !from.skinned && !to.skinned && thresholds.max_flat_effect_motion > 0.0f && flat(from) && flat(to))
                limit = std::min(limit, thresholds.max_flat_effect_motion);
            if (!from.skinned && !to.skinned && distance <= 2.0f) ++still_pairs;
            if (shared && flat_effect(from) && flat_effect(to)) {
                Moved now{true, {}, {}};
                const auto axes_from = axes_of(from, &c), axes_to = axes_of(to, nullptr);
                float straight = 1.0f; // the cosine of the axis that turned most
                for (std::size_t a = 0; a < 3u; ++a) {
                    if (length3(axes_from[a].data()) == 0.0f || length3(axes_to[a].data()) == 0.0f) continue;
                    float cosine = 0.0f;
                    for (std::size_t k = 0; k < 3u; ++k) cosine += axes_from[a][k] * axes_to[a][k];
                    straight = std::min(straight, cosine);
                }
                const float turn = std::acos(std::clamp(straight, -1.0f, 1.0f)) * 57.29578f;
                const bool turned = turn > thresholds.max_flat_effect_turn_degrees;
                const std::array<float, 3> &p = from.eye_translation, box_from = box_of(from), box_to = box_of(to);
                for (std::size_t k = 0; k < 3u; ++k) {
                    now.way[k] = to.eye_translation[k] - (c[k] * p[0] + c[4u + k] * p[1] + c[8u + k] * p[2] + c[12u + k]);
                    now.grown[k] = box_to[k] - box_from[k];
                }
                if (turned) limit = -1.0f;
                else out.max_effect_turn = std::max(out.max_effect_turn, turn);
                if (!turned && distance > limit && distance <= thresholds.max_own_motion) {
                    const float size = std::max(size_of(from), size_of(to));
                    const Moved &was = moved_[i];
                    bool believed = distance <= thresholds.flat_effect_share * size;
                    if (!believed && was.known) {
                        // The way of the flip before, turned with the camera.
                        std::array<float, 3> off{}, grown{};
                        for (std::size_t k = 0; k < 3u; ++k) {
                            off[k] = now.way[k] - (c[k] * was.way[0] + c[4u + k] * was.way[1] + c[8u + k] * was.way[2]);
                            grown[k] = now.grown[k] - was.grown[k];
                        }
                        believed = length3(off.data()) <= thresholds.flat_effect_steady * distance &&
                                   length3(grown.data()) <= thresholds.flat_effect_steady * size;
                    }
                    if (believed) {
                        limit = distance;
                        ++out.followed;
                        out.max_followed_motion = std::max(out.max_followed_motion, distance);
                    }
                }
                moved_now_[static_cast<std::size_t>(partner)] = now;
            }
            if (distance > limit) {
                out.newer_of[i] = Matching::kFollowCamera;
                ++out.rejected;
                out.refused.push_back({static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(partner), distance});
                out.max_rejected_motion = std::max(out.max_rejected_motion, distance);
                if (shared) ++out.rejected_shared;
            } else {
                out.max_own_motion = std::max(out.max_own_motion, distance);
            }
        }
    }

    float max_angle = thresholds.max_camera_angle_degrees;
    float max_distance = thresholds.max_camera_distance;
    if (previous_blended_) {
        max_angle = std::clamp(
            previous_angle_degrees_ * thresholds.continuous_growth + thresholds.continuous_angle_margin_degrees,
            max_angle, std::max(max_angle, thresholds.max_continuous_angle_degrees));
        max_distance =
            std::clamp(previous_distance_ * thresholds.continuous_growth + thresholds.continuous_distance_margin,
                max_distance, std::max(max_distance, thresholds.max_continuous_distance));
    }
    const bool only_more = out.camera_found && out.eligible_newer > out.eligible_older && out.matched >= thresholds.min_kept_draws &&
        static_cast<float>(out.matched) >= thresholds.min_kept_fraction * static_cast<float>(out.eligible_older);
    const bool only_less = out.camera_found && out.eligible_newer < out.eligible_older && out.matched >= thresholds.min_left_draws &&
        static_cast<float>(out.matched) >= thresholds.min_kept_fraction * static_cast<float>(out.eligible_newer) &&
        out.camera_distance <= thresholds.max_left_camera_distance &&
        out.camera_angle_degrees <= thresholds.max_left_camera_angle_degrees;
    if (out.eligible_newer == 0u || out.matched == 0u) {
        out.cut = "nothing to blend";
    } else if (!only_more && !only_less && static_cast<float>(out.matched) <
            thresholds.min_matched_fraction * static_cast<float>(std::max(out.eligible_newer, out.eligible_older)) &&
        (still_pairs < thresholds.min_still_pairs ||
            static_cast<float>(out.matched) <
                thresholds.min_matched_fraction * static_cast<float>(std::min(out.eligible_newer, out.eligible_older)))) {
        out.cut = "few draws match";
    } else if (out.camera_found && out.camera_angle_degrees > max_angle) {
        out.cut = "camera turned";
    } else if (out.camera_found && out.camera_distance > max_distance) {
        out.cut = "camera moved";
    }
    if (out.cut != nullptr) has_previous_camera_ = false;
    moved_.swap(moved_now_);
    if (out.cut != nullptr) moved_.clear();
    out.continued = out.cut == nullptr && out.camera_found &&
        (out.camera_angle_degrees > thresholds.max_camera_angle_degrees ||
            out.camera_distance > thresholds.max_camera_distance);
    previous_blended_ = out.cut == nullptr;
    previous_angle_degrees_ = out.camera_found ? out.camera_angle_degrees : 0.0f;
    previous_distance_ = out.camera_found ? out.camera_distance : 0.0f;
    return out;
}

namespace {

// How far a pair of instances may be apart, once the camera's motion is taken
// out, and still count as standing still: a unit, squared.
constexpr float kStillSquared = 1.0f;

// The squared distance between where the camera's motion `c` takes the older
// draw and where the newer one is, in eye space.
// Where a draw is in eye space: the center of its geometry when its triangles were seen, else its matrix's translation.
std::array<float, 3> eye_position(const DrawSummary &d) noexcept {
    if (d.world_points == 0u) return d.eye_translation;
    const float n = static_cast<float>(d.world_points);
    const float w[3] = {d.world_sum[0] / n, d.world_sum[1] / n, d.world_sum[2] / n};
    std::array<float, 3> out{};
    for (std::size_t row = 0; row < 3u; ++row)
        out[row] = d.view[row] * w[0] + d.view[4u + row] * w[1] + d.view[8u + row] * w[2] + d.view[12u + row];
    return out;
}

float distance_squared(const Matrix &c, const DrawSummary &from, const DrawSummary &to, bool use_geometry) noexcept {
    // Both by their geometry when both have it (instances that share a matrix differ only there), else by translation.
    const bool geometry = use_geometry && from.world_points != 0u && to.world_points != 0u;
    const std::array<float, 3> before = geometry ? eye_position(from) : from.eye_translation;
    const std::array<float, 3> after = geometry ? eye_position(to) : to.eye_translation;
    float sum = 0.0f;
    for (std::size_t row = 0; row < 3u; ++row) {
        const float d =
            after[row] - (c[row] * before[0] + c[4u + row] * before[1] + c[8u + row] * before[2] + c[12u + row]);
        sum += d * d;
    }
    return sum;
}

} // namespace

void Matcher::pair_nearest_instances(
    const std::vector<DrawSummary> &older, const std::vector<DrawSummary> &newer, const CutThresholds &thresholds) {
    Matching &out = result_;
    const Matrix &c = out.camera;
    done_slot_.assign(slots_.size(), 0u);
    for (std::size_t i = 0; i < older.size(); ++i) {
        const std::int32_t at = older_slot_[i];
        if (at < 0 || done_slot_[static_cast<std::size_t>(at)] != 0u) continue;
        done_slot_[static_cast<std::size_t>(at)] = 1u;
        const Slot &slot = slots_[static_cast<std::size_t>(at)];
        if (slot.newer_count < 2u && slot.older_count < 2u) continue;
        if (slot.newer_count > thresholds.max_nearest_instances || slot.older_count > thresholds.max_nearest_instances) {
            ++out.too_many_instances;
            continue;
        }
        // Most instances are scenery that stands still, drawn in the same
        // order every frame: when every pair in drawing order is where the
        // camera's motion puts it, that order is kept without a search.
        if (slot.older_count == slot.newer_count) {
            bool still = true;
            for (std::int32_t k = slot.older_first; k >= 0 && still; k = older_next_[static_cast<std::size_t>(k)]) {
                const std::int32_t partner = out.newer_of[static_cast<std::size_t>(k)];
                const Moved &moved = moved_[static_cast<std::size_t>(k)];
                still = partner >= 0 && !(moved.known && length3(moved.way.data()) > 1.0f) &&
                    distance_squared(c, older[static_cast<std::size_t>(k)], newer[static_cast<std::size_t>(partner)]) <=
                        kStillSquared;
            }
            if (still) continue;
        }
        instance_older_.clear();
        instance_newer_.clear();
        for (std::int32_t k = slot.older_first; k >= 0; k = older_next_[static_cast<std::size_t>(k)])
            instance_older_.push_back(k);
        for (std::int32_t k = slot.first; k >= 0; k = next_[static_cast<std::size_t>(k)]) instance_newer_.push_back(k);
        // Every pair's distance in the newer frame's eye space, with the
        // older instance carried there by the camera's motion; the nearest
        // pairs are taken first. Where each instance is gets worked out once,
        // not once per pair (a slot can hold 256 of them), both by its
        // geometry and by its translation: a pair uses its geometry only when
        // both instances have it.
        auto carry = [&](const std::array<float, 3> &p) {
            std::array<float, 3> out{};
            for (std::size_t row = 0; row < 3u; ++row)
                out[row] = c[row] * p[0] + c[4u + row] * p[1] + c[8u + row] * p[2] + c[12u + row];
            return out;
        };
        instance_from_.clear();
        instance_to_.clear();
        bool effects = true;
        for (const std::int32_t k : instance_older_) {
            const DrawSummary &d = older[static_cast<std::size_t>(k)];
            effects = effects && flat_effect(d);
            // An effect that was moving is looked for where it would be by now: the one behind it may have come to where it was.
            const auto ahead = [&](std::array<float, 3> p) {
                for (std::size_t row = 0; row < 3u; ++row) p[row] += moved_[static_cast<std::size_t>(k)].way[row];
                return carry(p);
            };
            instance_from_.push_back(ahead(d.eye_translation));
            instance_from_.push_back(d.world_points != 0u ? ahead(eye_position(d)) : std::array<float, 3>{});
        }
        for (const std::int32_t k : instance_newer_) {
            const DrawSummary &d = newer[static_cast<std::size_t>(k)];
            effects = effects && flat_effect(d);
            instance_to_.push_back(d.eye_translation);
            instance_to_.push_back(d.world_points != 0u ? eye_position(d) : std::array<float, 3>{});
        }
        candidates_.clear();
        for (std::size_t a = 0; a < instance_older_.size(); ++a) {
            const bool a_points = older[static_cast<std::size_t>(instance_older_[a])].world_points != 0u;
            for (std::size_t b = 0; b < instance_newer_.size(); ++b) {
                const bool both = a_points && newer[static_cast<std::size_t>(instance_newer_[b])].world_points != 0u;
                const std::array<float, 3> &from = instance_from_[2u * a + (both ? 1u : 0u)];
                const std::array<float, 3> &to = instance_to_[2u * b + (both ? 1u : 0u)];
                float sum = 0.0f;
                for (std::size_t row = 0; row < 3u; ++row) {
                    const float d = to[row] - from[row];
                    sum += d * d;
                }
                candidates_.push_back((static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(sum)) << 32u) |
                                      (static_cast<std::uint64_t>(a) << 16u) | static_cast<std::uint64_t>(b));
            }
        }
        std::vector<std::int32_t> &partner = instance_partner_;
        std::vector<std::uint8_t> &taken = instance_taken_;
        partner.assign(instance_older_.size(), Matching::kNoPartner);
        taken.assign(instance_newer_.size(), 0u);
        std::size_t left = std::min(instance_older_.size(), instance_newer_.size());
        auto take = [&](auto from, auto to) {
            for (auto it = from; it != to && left != 0u; ++it) {
                const auto a = static_cast<std::size_t>((*it >> 16u) & 0xFFFFu);
                const auto b = static_cast<std::size_t>(*it & 0xFFFFu);
                if (partner[a] != Matching::kNoPartner || taken[b] != 0u) continue;
                partner[a] = instance_newer_[b];
                taken[b] = 1u;
                --left;
            }
        };
        // The pairs are taken nearest first until every instance has one. Only the nearest few are sorted: most
        // instances find their partner among them. A pair of two instances still alone after them cannot be among
        // them, so only those pairs are sorted next.
        const std::size_t head = std::min(candidates_.size(), 8u * std::max<std::size_t>(left, 1u));
        if (head < candidates_.size()) std::nth_element(candidates_.begin(), candidates_.begin() + head, candidates_.end());
        std::sort(candidates_.begin(), candidates_.begin() + head);
        take(candidates_.begin(), candidates_.begin() + head);
        if (left != 0u && head < candidates_.size()) {
            const auto rest = std::remove_if(candidates_.begin() + head, candidates_.end(), [&](std::uint64_t key) {
                return partner[static_cast<std::size_t>((key >> 16u) & 0xFFFFu)] != Matching::kNoPartner ||
                       taken[static_cast<std::size_t>(key & 0xFFFFu)] != 0u;
            });
            std::sort(candidates_.begin() + head, rest);
            take(candidates_.begin() + head, rest);
        }
        // Nearest first goes wrong for things that follow one another: a cloud of dust stands next to where the one ahead of it just was,
        // takes that one's place, and the one ahead is left with the way back to the last: a landing monster's dust jumped back at every
        // flip (Freedom Unite's Teostra, 2026-12-30). So two pairs change partners when all of them together then move clearly less, a
        // change of size counting as a way too. What stands still keeps its partner.
        if (instance_older_.size() <= 64u && instance_newer_.size() <= 64u) {
            instance_place_.assign(instance_older_.size(), -1);
            for (std::size_t a = 0; a < partner.size(); ++a) {
                for (std::size_t b = 0; b < instance_newer_.size() && partner[a] >= 0; ++b)
                    if (instance_newer_[b] == partner[a]) instance_place_[a] = static_cast<std::int32_t>(b);
            }
            // How each effect's sheet stands, too: those of one cloud have about the same place, and only their turn tells them apart. Blended
            // into another's, a sheet turned in the pictures between and back at the flip.
            if (effects) {
                instance_axes_from_.clear();
                instance_axes_to_.clear();
                for (const std::int32_t k : instance_older_) instance_axes_from_.push_back(axes_of(older[static_cast<std::size_t>(k)], &c));
                for (const std::int32_t k : instance_newer_) instance_axes_to_.push_back(axes_of(newer[static_cast<std::size_t>(k)], nullptr));
            }
            const auto way = [&](std::size_t a, std::int32_t b) {
                if (b < 0) return 0.0f;
                const DrawSummary &from = older[static_cast<std::size_t>(instance_older_[a])];
                const DrawSummary &to = newer[static_cast<std::size_t>(instance_newer_[static_cast<std::size_t>(b)])];
                const bool both = from.world_points != 0u && to.world_points != 0u;
                const std::array<float, 3> &grew = moved_[static_cast<std::size_t>(instance_older_[a])].grown;
                const std::array<float, 3> &p = instance_from_[2u * a + (both ? 1u : 0u)];
                const std::array<float, 3> &q = instance_to_[2u * static_cast<std::size_t>(b) + (both ? 1u : 0u)];
                float sum = 0.0f;
                for (std::size_t k = 0; k < 3u; ++k) {
                    const float grown = both ? (to.world_high[k] - to.world_low[k]) - (from.world_high[k] - from.world_low[k]) - grew[k] : 0.0f;
                    sum += (q[k] - p[k]) * (q[k] - p[k]) + grown * grown;
                }
                if (effects) {
                    const float half = 0.5f * std::min(size_of(from), size_of(to));
                    const auto &then = instance_axes_from_[a], &now = instance_axes_to_[static_cast<std::size_t>(b)];
                    for (std::size_t axis = 0; axis < 3u; ++axis)
                        for (std::size_t k = 0; k < 3u; ++k) {
                            const float off = half * (now[axis][k] - then[axis][k]);
                            sum += off * off;
                        }
                }
                return std::sqrt(sum);
            };
            bool changed = true;
            for (int round = 0; round < 8 && changed; ++round) {
                changed = false;
                for (std::size_t a = 0; a < instance_place_.size(); ++a) {
                    for (std::size_t other = a + 1u; other < instance_place_.size(); ++other) {
                        std::int32_t &one = instance_place_[a], &two = instance_place_[other];
                        if (one < 0 || two < 0) continue;
                        const float now_a = way(a, one), now_other = way(other, two);
                        if (now_a <= 1.0f || now_other <= 1.0f || way(a, two) + way(other, one) >= 0.9f * (now_a + now_other)) continue;
                        std::swap(one, two);
                        changed = true;
                    }
                }
            }
            // Effects in a row, each now where the one ahead of it was: as good a way for all of them together is that one stood still for
            // each and the first went back to the end of the row. As many as before and no longer a way in the order they are drawn:
            // that order, which the game's pool of them keeps.
            if (effects && instance_older_.size() == instance_newer_.size()) {
                float found = 0.0f, in_order = 0.0f;
                for (std::size_t a = 0; a < instance_place_.size(); ++a) {
                    found += way(a, instance_place_[a]);
                    in_order += way(a, static_cast<std::int32_t>(a));
                }
                if (in_order <= 1.01f * found + 1.0f)
                    for (std::size_t a = 0; a < instance_place_.size(); ++a) instance_place_[a] = static_cast<std::int32_t>(a);
            }
            for (std::size_t a = 0; a < partner.size(); ++a)
                if (instance_place_[a] >= 0) partner[a] = instance_newer_[static_cast<std::size_t>(instance_place_[a])];
        }
        for (std::size_t a = 0; a < instance_older_.size(); ++a) {
            std::int32_t &was = out.newer_of[static_cast<std::size_t>(instance_older_[a])];
            if (was == partner[a]) continue;
            if (was >= 0) --out.matched;
            if (partner[a] >= 0) ++out.matched;
            was = partner[a];
            ++out.repaired;
            if (effects) ++out.reordered;
        }
    }
}

Matrix blend_affine(const Matrix &a, const Matrix &b, float t) noexcept {
    Matrix out = blend_linear(a, b, t);
    for (std::uint32_t column = 0; column < 3u; ++column) {
        float *axis = out.data() + column * 4u;
        const float length = length3(axis);
        if (length < 1e-12f) continue;
        const float wanted = length3(a.data() + column * 4u) * (1.0f - t) + length3(b.data() + column * 4u) * t;
        const float scale = wanted / length;
        for (std::uint32_t row = 0; row < 3u; ++row) axis[row] *= scale;
    }
    return out;
}

Matrix multiply(const Matrix &a, const Matrix &b) noexcept {
    Matrix out{};
    for (std::uint32_t column = 0; column < 4u; ++column) {
        for (std::uint32_t row = 0; row < 4u; ++row) {
            float sum = 0.0f;
            for (std::uint32_t k = 0; k < 4u; ++k) sum += a[k * 4u + row] * b[column * 4u + k];
            out[column * 4u + row] = sum;
        }
    }
    return out;
}

Matrix blend_linear(const Matrix &a, const Matrix &b, float t) noexcept {
    Matrix out{};
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = a[i] + (b[i] - a[i]) * t;
    return out;
}

float rotation_angle_degrees(const Matrix &a, const Matrix &b) noexcept {
    // trace(Ra^T Rb) = 1 + 2 cos(angle) for two rotations; the columns are
    // normalised first so a uniform scale does not read as a turn.
    float trace = 0.0f;
    for (std::uint32_t column = 0; column < 3u; ++column) {
        const float *x = a.data() + column * 4u;
        const float *y = b.data() + column * 4u;
        const float lengths = length3(x) * length3(y);
        if (lengths < 1e-12f) return 180.0f;
        trace += (x[0] * y[0] + x[1] * y[1] + x[2] * y[2]) / lengths;
    }
    const float cosine = std::clamp((trace - 1.0f) * 0.5f, -1.0f, 1.0f);
    return std::acos(cosine) * 180.0f / kPi;
}

float blend_offset(float from, float to, float t, float max_scroll) noexcept {
    return scrolls(from, to, max_scroll) ? from + (to - from) * t : from;
}

bool affine_inverse(const Matrix &m, Matrix &out) noexcept {
    // The 3x3 part by its adjugate; column-major, element (row, column) at
    // column * 4 + row.
    const auto at = [&](int row, int column) { return m[static_cast<std::size_t>(column * 4 + row)]; };
    const float c00 = at(1, 1) * at(2, 2) - at(1, 2) * at(2, 1);
    const float c01 = at(1, 2) * at(2, 0) - at(1, 0) * at(2, 2);
    const float c02 = at(1, 0) * at(2, 1) - at(1, 1) * at(2, 0);
    const float determinant = at(0, 0) * c00 + at(0, 1) * c01 + at(0, 2) * c02;
    if (!(std::fabs(determinant) > 1e-12f)) return false;
    const float f = 1.0f / determinant;
    Matrix r{};
    const auto set = [&](int row, int column, float value) { r[static_cast<std::size_t>(column * 4 + row)] = value; };
    set(0, 0, c00 * f);
    set(1, 0, c01 * f);
    set(2, 0, c02 * f);
    set(0, 1, (at(0, 2) * at(2, 1) - at(0, 1) * at(2, 2)) * f);
    set(1, 1, (at(0, 0) * at(2, 2) - at(0, 2) * at(2, 0)) * f);
    set(2, 1, (at(0, 1) * at(2, 0) - at(0, 0) * at(2, 1)) * f);
    set(0, 2, (at(0, 1) * at(1, 2) - at(0, 2) * at(1, 1)) * f);
    set(1, 2, (at(0, 2) * at(1, 0) - at(0, 0) * at(1, 2)) * f);
    set(2, 2, (at(0, 0) * at(1, 1) - at(0, 1) * at(1, 0)) * f);
    for (int row = 0; row < 3; ++row) {
        float sum = 0.0f;
        for (int k = 0; k < 3; ++k)
            sum += r[static_cast<std::size_t>(k * 4 + row)] * m[static_cast<std::size_t>(12 + k)];
        set(row, 3, -sum);
    }
    r[15] = 1.0f;
    out = r;
    return true;
}

namespace {

using Vec3 = std::array<float, 3>;

Vec3 cross(const Vec3 &a, const Vec3 &b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
float dot(const Vec3 &a, const Vec3 &b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// The rotation by `angle` radians about the unit `axis`, as a 3x3 inside a
// column-major 4x4.
void put_rotation(Matrix &m, const Vec3 &u, float angle) noexcept {
    const float c = std::cos(angle), s = std::sin(angle), k = 1.0f - c;
    m[0] = c + u[0] * u[0] * k;
    m[1] = u[1] * u[0] * k + u[2] * s;
    m[2] = u[2] * u[0] * k - u[1] * s;
    m[4] = u[0] * u[1] * k - u[2] * s;
    m[5] = c + u[1] * u[1] * k;
    m[6] = u[2] * u[1] * k + u[0] * s;
    m[8] = u[0] * u[2] * k + u[1] * s;
    m[9] = u[1] * u[2] * k - u[0] * s;
    m[10] = c + u[2] * u[2] * k;
}

} // namespace

RigidMotion rigid_motion(const Matrix &m) noexcept {
    RigidMotion motion{};
    if (!affine_inverse(m, motion.inverse)) return motion;
    // The nearest rotation's quaternion, from the columns normalised.
    std::array<Vec3, 3> column{};
    for (std::size_t c = 0; c < 3u; ++c) {
        const float length = length3(m.data() + c * 4u);
        if (length < 1e-12f) return motion;
        for (std::size_t r = 0; r < 3u; ++r) column[c][r] = m[c * 4u + r] / length;
    }
    const float trace = column[0][0] + column[1][1] + column[2][2];
    float w = 0.0f, x = 0.0f, y = 0.0f, z = 0.0f;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        w = 0.25f * s;
        x = (column[1][2] - column[2][1]) / s;
        y = (column[2][0] - column[0][2]) / s;
        z = (column[0][1] - column[1][0]) / s;
    } else if (column[0][0] > column[1][1] && column[0][0] > column[2][2]) {
        const float s = std::sqrt(1.0f + column[0][0] - column[1][1] - column[2][2]) * 2.0f;
        w = (column[1][2] - column[2][1]) / s;
        x = 0.25f * s;
        y = (column[1][0] + column[0][1]) / s;
        z = (column[2][0] + column[0][2]) / s;
    } else if (column[1][1] > column[2][2]) {
        const float s = std::sqrt(1.0f + column[1][1] - column[0][0] - column[2][2]) * 2.0f;
        w = (column[2][0] - column[0][2]) / s;
        x = (column[1][0] + column[0][1]) / s;
        y = 0.25f * s;
        z = (column[2][1] + column[1][2]) / s;
    } else {
        const float s = std::sqrt(1.0f + column[2][2] - column[0][0] - column[1][1]) * 2.0f;
        w = (column[0][1] - column[1][0]) / s;
        x = (column[2][0] + column[0][2]) / s;
        y = (column[2][1] + column[1][2]) / s;
        z = 0.25f * s;
    }
    if (w < 0.0f) {
        w = -w;
        x = -x;
        y = -y;
        z = -z;
    }
    const float sine = std::sqrt(x * x + y * y + z * z);
    motion.translation = {m[12], m[13], m[14]};
    motion.angle = 2.0f * std::atan2(sine, w);
    motion.valid = true;
    if (sine < 1e-6f) {
        motion.angle = 0.0f;
        motion.slide = motion.translation;
        return motion;
    }
    motion.axis = {x / sine, y / sine, z / sine};
    const Vec3 &u = motion.axis;
    const Vec3 &p = motion.translation;
    const float along = dot(p, u);
    motion.slide = {u[0] * along, u[1] * along, u[2] * along};
    const Vec3 across{p[0] - motion.slide[0], p[1] - motion.slide[1], p[2] - motion.slide[2]};
    // The point the turn leaves in place: (I - R) c = across, with c on the
    // plane through the origin across the axis.
    const float cotangent = 1.0f / std::tan(0.5f * motion.angle);
    const Vec3 side = cross(u, across);
    motion.centre = {0.5f * (across[0] + cotangent * side[0]), 0.5f * (across[1] + cotangent * side[1]),
        0.5f * (across[2] + cotangent * side[2])};
    return motion;
}

Matrix rigid_at(const RigidMotion &motion, float t) noexcept {
    Matrix out{};
    out[0] = out[5] = out[10] = out[15] = 1.0f;
    if (!motion.valid) return out;
    put_rotation(out, motion.axis, motion.angle * t);
    // x -> R_t (x - c) + c + t * slide
    const Vec3 &c = motion.centre;
    for (std::size_t row = 0; row < 3u; ++row) {
        const float turned = out[row] * c[0] + out[4u + row] * c[1] + out[8u + row] * c[2];
        out[12u + row] = c[row] - turned + t * motion.slide[row];
    }
    return out;
}

Matrix blend_eye(const Matrix &older, const Matrix &newer, const RigidMotion &camera, float t) noexcept {
    if (older == newer) return older;
    if (!camera.valid) return blend_affine(older, newer, t);
    // The newer transform as the older camera would have seen it, then the
    // camera's own motion a fraction of the way.
    const Matrix own = multiply(camera.inverse, newer);
    return multiply(rigid_at(camera, t), blend_affine(older, own, t));
}

bool rigid_between(const Matrix &older, const Matrix &newer, RigidMotion &out) noexcept {
    Matrix older_inverse{};
    if (!affine_inverse(older, older_inverse)) return false;
    const Matrix m = multiply(newer, older_inverse);
    // A rotation: unit columns at right angles, turning the right way round.
    constexpr float kTolerance = 2e-3f;
    for (std::size_t a = 0; a < 3u; ++a) {
        for (std::size_t b = a; b < 3u; ++b) {
            const float d = m[a * 4u] * m[b * 4u] + m[a * 4u + 1u] * m[b * 4u + 1u] + m[a * 4u + 2u] * m[b * 4u + 2u];
            if (std::fabs(d - (a == b ? 1.0f : 0.0f)) > kTolerance) return false;
        }
    }
    const float det = m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]);
    if (det <= 0.0f) return false;
    out = rigid_motion(m);
    return out.valid;
}

Matrix follow_rigid(const Matrix &older, const RigidMotion &motion, float t) noexcept {
    return multiply(rigid_at(motion, t), older);
}

} // namespace mhf::psp::interpolation
