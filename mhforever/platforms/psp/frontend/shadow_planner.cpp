// Projected shadows, worked out on the CPU: see shadow_planner.hpp and docs/05-runtime-hle.md §6. Moved here from the
// OpenGL renderer (gl_backend.cpp) unchanged, so that the Vulkan renderer draws the same shadows.

#include "shadow_planner.hpp"
#include "shadow_pairs.hpp"
#include "texture_pack.hpp"
#include "texture_replacer.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace mhf::psp::shadow {

static_assert(field_rect(0).size == Planner::kPlayerMapSize);

namespace {

// GE registers used here (see platforms/psp/gpu/ge.cpp).
enum Reg : std::uint32_t {
    kTextureMapEnable = 0x1E, kFogEnable = 0x1F, kAlphaBlendEnable = 0x21, kAlphaTestEnable = 0x22, kZTestEnable = 0x23,
    kStencilTestEnable = 0x24, kViewportXScale = 0x42, kViewportYScale = 0x43, kViewportZScale = 0x44, kViewportXCenter = 0x45,
    kViewportYCenter = 0x46, kViewportZCenter = 0x47, kOffsetX = 0x4C, kOffsetY = 0x4D, kTexAddr0 = 0xA0, kTexBufWidth0 = 0xA8,
    kTexWrap = 0xC7, kTexFunc = 0xC9, kFogColor = 0xCF, kAlphaTest = 0xDB, kBlendMode = 0xDF, kBlendFixedA = 0xE0,
    kBlendFixedB = 0xE1, kZWriteDisable = 0xE7, kMaskRgb = 0xE8,
};

} // namespace

Planner::Planner(LiveSettings &live) : live_(&live) {
    if (const char *on = std::getenv("MHF_SHADOW"); on != nullptr && on[0] != '0') live_->shadow = true;
    list_air_.insert(live_->shadow_air_textures.begin(), live_->shadow_air_textures.end());
    list_solid_.insert(live_->shadow_solid_textures.begin(), live_->shadow_solid_textures.end());
    list_cave_.insert(live_->shadow_cave_textures.begin(), live_->shadow_cave_textures.end());
    list_haze_.insert(live_->shadow_haze_textures.begin(), live_->shadow_haze_textures.end());
    zone_names_ = live_->shadow_zone_names;
    zone_totals_.assign(zone_names_.size(), 0);
    for (const auto &[hash, zone] : live_->shadow_zone_textures) {
        zone_by_texture_.emplace(hash, zone);
        ++zone_totals_[static_cast<std::size_t>(zone)];
    }
}

Planner::~Planner() = default;

void Planner::set_quality(int quality) {
    quality_used_ = std::clamp(quality, 0, quality_most_);
    size_ = 2048 << quality_used_;
}

// There was no memory for maps of this size: one size smaller from now on. False: there is none.
bool Planner::lower_quality() {
    if (quality_used_ <= 0) {
        quality_used_ = -1; // no maps at all, until the player chooses another quality
        return false;
    }
    quality_most_ = quality_used_ - 1;
    set_quality(quality_most_);
    seen_built_ = false;
    return true;
}

bool Planner::quality_change_due() const {
    const int asked = live_->shadow_quality.load(std::memory_order_relaxed);
    if (quality_used_ < 0) return asked != quality_asked_;
    return std::clamp(asked, 0, asked != quality_asked_ && quality_asked_ >= 0 ? 2 : quality_most_) != quality_used_;
}

// The size of the maps, when the menu changes it. The kept scenery's map changes too, and is drawn again.
bool Planner::quality_changed() {
    const int before = quality_used_;
    // Another choice of the player's: there may be memory now that there was not.
    const int asked = live_->shadow_quality.load(std::memory_order_relaxed);
    if (std::exchange(quality_asked_, asked) != asked) quality_most_ = 2;
    else if (quality_used_ < 0) return false;
    set_quality(asked);
    if (quality_used_ == before) return false;
    seen_built_ = false;
    return true;
}

TextureLook Planner::look_at_texture(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, std::uint16_t max_seen_v,
                                     std::vector<std::uint32_t> &pixels, bool decoded) {
    TextureLook look;
    // Which textures really have holes (leaves, fronds): the game leaves the alpha test on for plain rock and ground too.
    if (info.format == 0) {
        look.holes = 0.0f; // 5650: no alpha
    } else {
        if (!decoded) {
            pixels.resize(static_cast<std::size_t>(info.width) * info.height);
            ge.decode_texture(pixels.data());
        }
        std::size_t clear = 0;
        for (const std::uint32_t px : pixels) clear += (px >> 24u) < 128u ? 1u : 0u;
        look.holes = pixels.empty() ? 0.0f : static_cast<float>(clear) / static_cast<float>(pixels.size());
    }
    // Which zone of which map it belongs to, by the game's own texture: no pack is needed for this.
    look.zone = -1;
    if (!zone_by_texture_.empty()) {
        if (!zone_keys_) zone_keys_ = textures::Pack::keys_only();
        textures::Key zone_key;
        std::uint32_t covered_w = info.width, covered_h = info.height;
        const auto memory = [&ge](std::uint32_t address, std::uint32_t size) { return ge.guest_bytes(address, size); };
        if (zone_keys_->key_of(textures::texture_facts(ge, info, max_seen_v), memory, zone_key, covered_w, covered_h)) {
            if (const auto zone = zone_by_texture_.find(zone_key.data); zone != zone_by_texture_.end()) look.zone = zone->second;
        }
    }
    return look;
}

void Planner::tags(std::uint64_t tex_hash, bool textured, bool &haze, bool &listed) const {
    // The tower's beams of light, in the maps looked at since: the older ones stay as they were.
    bool beam = false;
    if (tex_hash == 0x2bd4dc20a8ac9a3bull && zone_ >= 0) {
        const std::string &map = zone_names_[static_cast<std::size_t>(zone_)];
        beam = map.rfind("areas/hunting/tower_1_2/", 0) == 0 || map.rfind("areas/hunting/great_forest/", 0) == 0 || map.rfind("areas/hunting/old_jungle/", 0) == 0;
    }
    haze = textured && (list_haze_.count(tex_hash) != 0 || beam);
    listed = textured && (list_air_.count(tex_hash) != 0 || list_solid_.count(tex_hash) != 0 ||
                          list_cave_.count(tex_hash) != 0 || list_haze_.count(tex_hash) != 0);
}

void Planner::note_scene(const gpu::Ge &ge, std::uint32_t address, std::uint64_t frame) {
    frame_ = frame;
    if ((ge.reg(kZTestEnable) & 1u) == 0 || (ge.reg(kZWriteDisable) & 1u) != 0) return;
    const auto &p = ge.proj_matrix().m;
    proj_[0] = p[0], proj_[1] = p[5], proj_[2] = p[10], proj_[3] = p[11], proj_[4] = p[14], proj_[5] = p[15];
    vz_[0] = gpu::float24(ge.reg(kViewportZScale));
    vz_[1] = gpu::float24(ge.reg(kViewportZCenter));
    if ((ge.reg(kFogEnable) & 1u) != 0) {
        fog_[0] = gpu::float24(ge.reg(0xCDu));
        fog_[1] = gpu::float24(ge.reg(0xCEu));
        fog_frame_ = frame_;
    }
    vp_[0] = gpu::float24(ge.reg(kViewportXScale));
    vp_[1] = gpu::float24(ge.reg(kViewportYScale));
    vp_[2] = gpu::float24(ge.reg(kViewportXCenter)) - static_cast<float>(ge.reg(kOffsetX) & 0xFFFFu) / 16.0f;
    vp_[3] = gpu::float24(ge.reg(kViewportYCenter)) - static_cast<float>(ge.reg(kOffsetY) & 0xFFFFu) / 16.0f;
    scene_address_ = address;
    scene_frame_ = frame_;
}

bool Planner::due(std::uint32_t address, std::uint64_t frame) {
    frame_ = frame;
    if (scene_frame_ != frame_ || done_frame_ == frame_ || scene_address_ != address) return false;
    done_frame_ = frame_;
    return true;
}

bool Planner::moving(std::uint32_t layer, std::uint64_t tex_hash, bool through, std::uint64_t frame) {
    frame_ = frame;
    if (zone_ != fx_zone_) {
        fx_zone_ = zone_;
        fx_zone_frame_ = frame_;
        fx_map_textures_.clear();
    }
    if (layer != gpu::DrawInfo::kNoLayer && layer >= 6u && tex_hash != 0u && !through && frame_ - fx_zone_frame_ < 20u) {
        fx_map_textures_.insert(tex_hash);
    }
    return fx_map_textures_.count(tex_hash) == 0;
}

// ---------------------------------------------------------------- the game's round shadows

void Planner::blob_shade(const BlobCorner &k, float u0, float v0, float u1, float v1, float *shade) {
    if (k.texels.empty() || k.width == 0 || k.height == 0) return;
    const auto x0 = static_cast<std::uint32_t>(std::clamp(u0 * k.width, 0.0f, k.width - 1.0f));
    const auto x1 = static_cast<std::uint32_t>(std::clamp(u1 * k.width, 0.0f, k.width - 1.0f));
    const auto y0 = static_cast<std::uint32_t>(std::clamp(v0 * k.height, 0.0f, k.height - 1.0f));
    const auto y1 = static_cast<std::uint32_t>(std::clamp(v1 * k.height, 0.0f, k.height - 1.0f));
    double sum[3]{}, weight = 0.0;
    for (std::uint32_t y = y0; y <= y1; ++y) {
        for (std::uint32_t x = x0; x <= x1; ++x) {
            const std::uint32_t px = k.texels[static_cast<std::size_t>(y) * k.width + x];
            const double alpha = static_cast<double>(px >> 24u);
            for (int i = 0; i < 3; ++i) sum[i] += alpha * static_cast<double>((px >> (8u * i)) & 0xFFu);
            weight += alpha;
        }
    }
    if (weight <= 0.0) return;
    for (int i = 0; i < 3; ++i) shade[i] = static_cast<float>(sum[i] / weight / 255.0);
}
bool Planner::hidden_round_shadow(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c) {
    if (live_ == nullptr || !live_->shadow.load(std::memory_order_relaxed)) return false;
    const std::uint32_t tex = (ge.reg(kTexAddr0) & 0xFFFFF0u) | ((ge.reg(kTexBufWidth0) & 0x0F0000u) << 8u);
    if (hidden_round_shadow_rule(ge, a)) {
        BlobCorner &k = blob_corners_[tex];
        bool grew = false;
        for (const gpu::Vertex *v : {&a, &b, &c}) {
            if (v->u < k.u0) k.u0 = v->u, grew = true;
            if (v->u > k.u1) k.u1 = v->u, grew = true;
            if (v->v < k.v0) k.v0 = v->v, grew = true;
            if (v->v > k.v1) k.v1 = v->v, grew = true;
        }
        if (k.texels.empty() && (ge.reg(kTextureMapEnable) & 1u) != 0) {
            const auto info = ge.texture_info();
            if (info.width != 0 && info.height != 0 && info.width <= 1024 && info.height <= 1024) {
                k.width = info.width;
                k.height = info.height;
                k.texels.resize(static_cast<std::size_t>(info.width) * info.height);
                ge.decode_texture(k.texels.data());
                grew = true;
            }
        }
        if (grew) blob_shade(k);
        return true;
    }
    if (!a.has_world || (ge.reg(kAlphaBlendEnable) & 1u) == 0 || (ge.reg(kTextureMapEnable) & 1u) == 0 || ge.reg(kBlendMode) != 0x32u) return false;
    // A shadow has no colour of its own. Smoke that burns out does (a foot in lava: from orange to black, while it fades): as dark
    // as a shadow towards its end, it was gone from one picture to the next.
    const float brightest = std::max({a.r, a.g, a.b}), darkest = std::min({a.r, a.g, a.b});
    if (brightest - darkest > std::max(2.0f, 0.25f * brightest)) return false;
    const auto corner = blob_corners_.find(tex);
    if (corner == blob_corners_.end()) return false;
    BlobCorner &k = corner->second;
    constexpr float e = 0.002f;
    bool inside = true;
    for (const gpu::Vertex *v : {&a, &b, &c})
        inside = inside && v->u >= k.u0 - e && v->u <= k.u1 + e && v->v >= k.v0 - e && v->v <= k.v1 + e;
    // As dark as the hunters' round shadow comes out (their grey of up to 35 over the image): up to 60 of 255.
    float out = std::max({a.r * k.shade[0], a.g * k.shade[1], a.b * k.shade[2]});
    // Some monsters' round shadow is another image of the same size next to the hunters' (the snowy mountains: just
    // above it), learnt only where one was also drawn the hunters' way. A place of that size, as dark: one too.
    if (!inside) {
        const float u0 = std::min({a.u, b.u, c.u}), u1 = std::max({a.u, b.u, c.u});
        const float v0 = std::min({a.v, b.v, c.v}), v1 = std::max({a.v, b.v, c.v});
        const float w = k.u1 - k.u0, h = k.v1 - k.v0;
        if (w > 0.0f && h > 0.0f && std::fabs((u1 - u0) - w) <= 0.15f * w + e && std::fabs((v1 - v0) - h) <= 0.15f * h + e && !k.texels.empty()) {
            const std::uint64_t where = static_cast<std::uint64_t>(std::lround(u0 * 4096.0f)) << 32u | static_cast<std::uint32_t>(std::lround(v0 * 4096.0f));
            auto cell = k.cells.find(where);
            if (cell == k.cells.end()) {
                std::array<float, 3> shade{1.0f, 1.0f, 1.0f};
                blob_shade(k, u0, v0, u1, v1, shade.data());
                cell = k.cells.emplace(where, shade).first;
            }
            out = std::max({a.r * cell->second[0], a.g * cell->second[1], a.b * cell->second[2]});
            inside = true;
        }
    }
    inside = inside && out <= 60.0f;
    return inside && live_ != nullptr && live_->shadow.load(std::memory_order_relaxed);
}

// The game's own round shadows under hunters and monsters: over the ground without writing the depth, always the same dark
// grey, and nothing else that dark was drawn with this alpha test. One that fades is one too when it is truly grey: after a load the
// characters fade in with their round shadows, before the image was learnt from a whole one, and for eight flips both shadows
// were in the picture.
bool Planner::hidden_round_shadow_rule(const gpu::Ge &ge, const gpu::Vertex &a) {
    if ((ge.reg(kZWriteDisable) & 1u) == 0 || ge.reg(kBlendMode) != 0x32u || ge.reg(kAlphaTest) != 0x00FF0006u) return false;
    const auto dark_grey = [](float value) { return value >= 15.0f && value <= 35.0f; };
    if (!dark_grey(a.r) || !dark_grey(a.g) || !dark_grey(a.b)) return false;
    if (a.a < 250.0f && std::max({a.r, a.g, a.b}) - std::min({a.r, a.g, a.b}) > 1.0f) return false;
    return live_ != nullptr && live_->shadow.load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------- the picture's 3D

// No 3D for a while: a load. Pictures being written out (MHF_VK_DUMP) are slower than that all the time, so not by the clock then.
bool Planner::paused(std::chrono::steady_clock::time_point now) const {
    // MHF_SHADOW_PAUSE_MS: that limit (the tests, whose software renderer can take longer for a picture on a busy machine).
    static const auto limit = std::chrono::milliseconds([] {
        const char *ms = std::getenv("MHF_SHADOW_PAUSE_MS");
        return ms != nullptr ? std::atoi(ms) : std::getenv("MHF_VK_DUMP") != nullptr ? 3000 : 150;
    }());
    return now - last_scene_ > limit;
}

void Planner::begin_draw(const gpu::DrawInfo &draw, std::uint64_t frame) {
    frame_ = frame;
    draw_ok_ = false;
    if (!draw.same_state || capture_frame_ != frame_) group_known_ = facts_known_ = like_known_ = false;
    if (!live_->shadow.load(std::memory_order_relaxed) || draw.through || draw.clear) return;
    if (capture_frame_ != frame_) {
        capture_frame_ = frame_;
        groups_.clear();
        draws_.clear();
        vertices_.clear();
        sources_.clear();
        depths_.clear();
        skipped_ = 0;
        // Only while the side shade will not be worked out again, and with the scenery's shadows kept.
        left_known_ = 0u;
        left_before_.swap(left_now_);
        left_now_.clear();
        left_next_ = 0;
        // Nor after a pause: plan() then works the side shade out again, and without them it would miss most of the scenery.
        leave_known_ = !known_.empty() && seen_built_ && facing_reusable_ && facing_age_ < facing_flips() && !paused(std::chrono::steady_clock::now());
        light_ok_ = false;
    }
    draw_vertices_ = draw.vertex_address;
    if (group_known_) { // the state of the draw before: its group and viewport too
        draw_ok_ = first_triangle_ = true;
        return;
    }
    const bool skinned = ((draw.vertex_type >> 9u) & 3u) != 0;
    const auto same = [&](const Group &g) { return g.skinned == skinned && g.world == draw.world && g.view == draw.view; };
    if (group_ >= groups_.size() || !same(groups_[group_])) {
        std::size_t i = 0;
        while (i < groups_.size() && !same(groups_[i])) ++i;
        if (i == groups_.size()) {
            if (i >= 1024u) return;
            Group &g = groups_.emplace_back();
            g.world = draw.world;
            g.view = draw.view;
            g.skinned = skinned;
            if (i != 0u) {
                const auto &first = groups_.front().world;
                const float dx = g.world[9] - first[9], dy = g.world[10] - first[10], dz = g.world[11] - first[11];
                g.place = static_cast<std::uint64_t>(std::sqrt(dx * dx + dy * dy + dz * dz) / 16.0f + 0.5f);
            }
            for (int c = 0; c < 3; ++c) {
                const float *m = draw.world.data() + 3 * c;
                const float length = std::max(std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]), 1e-6f);
                for (int k = 0; k < 3; ++k) g.axis[c][k] = m[k] / length;
            }
            for (int c = 0; c < 4; ++c) {
                for (int k = 0; k < 3; ++k) {
                    g.view_lanes[c][k] = g.view[static_cast<std::size_t>(3 * c + k)];
                    if (c < 3) g.axis_lanes[c][k] = g.axis[k][c];
                }
            }
        }
        group_ = static_cast<std::uint32_t>(i);
    }
    draw_vz_[0] = draw.viewport[2];
    draw_vz_[1] = draw.viewport[5];
    draw_ok_ = true;
    first_triangle_ = true;
    group_known_ = true;
}

// What is not in the depth (effects, glows) casts nothing, and neither does anything drawn somewhere else.
bool Planner::depth_kept(const gpu::Ge &ge) {
    if ((ge.reg(kZTestEnable) & 1u) == 0 || (ge.reg(kZWriteDisable) & 1u) != 0 || vertices_.size() > 7500000u) {
        draw_ok_ = false;
        ++skipped_;
        return false;
    }
    return true;
}

bool Planner::start_draw(const gpu::Ge &ge, const gpu::Vertex &a, const DrawFacts &facts) {
    std::uint64_t known_key = 1469598103934665603ull;
    // Many pieces share their buffer of vertices: the first one read tells them apart. None if the camera cut that corner off.
    for (const std::uint64_t v : {static_cast<std::uint64_t>(draw_vertices_), static_cast<std::uint64_t>(a.source), facts.texture_hash, groups_[group_].place}) known_key = (known_key ^ v) * 1099511628211ull;
    if (a.source == 0u) known_key = 0u;
    // One in eight stays: they say where the scenery is now.
    if (leave_known_ && (known_key >> 40u & 7u) != 0u) {
        // The game draws the scenery in the same order every time: the piece is most likely the one that came next the last time.
        // Those that are not known are remembered as well (no triangles): they would be looked for in the table every time.
        const KnownPiece *found = nullptr;
        for (std::size_t i = left_next_, end = std::min(left_next_ + 4, left_before_.size()); i < end; ++i) {
            if (left_before_[i].first != known_key) continue;
            found = &left_before_[i].second;
            left_next_ = i + 1;
            break;
        }
        if (found == nullptr) found = known_.find(known_key);
        left_now_.emplace_back(known_key, found != nullptr ? *found : KnownPiece{});
        if (found != nullptr && found->triangles != 0u) {
            Group &g = groups_[group_];
            for (int k = 0; k < 3; ++k) {
                g.low[k] = std::min(g.low[k], found->low[k]);
                g.high[k] = std::max(g.high[k], found->high[k]);
            }
            g.triangles += found->triangles;
            ++left_known_;
            draw_ok_ = false;
            return false;
        }
    }
    if (like_known_) { // the same state as the draw before: the same draw but for where its vertices are
        Draw &d = draws_.emplace_back(like_);
        d.known_key = known_key;
        d.first = static_cast<std::uint32_t>(vertices_.size() / 5u);
        d.vertices = draw_vertices_;
        return true;
    }
    Draw d;
    d.known_key = known_key;
    d.group = group_;
    d.first = static_cast<std::uint32_t>(vertices_.size() / 5u);
    d.target = facts.target;
    d.texture = facts.texture;
    std::copy(facts.xform, facts.xform + 4, d.xform);
    // Cut-outs: the map keeps the shape the game's alpha test gives.
    const std::uint32_t tex_func = ge.reg(kTexFunc), wrap = ge.reg(kTexWrap);
    const bool texture_alpha = d.texture != 0 && (tex_func & 0x100u) != 0 && (tex_func & 7u) != 1u;
    if (texture_alpha && (ge.reg(kAlphaTestEnable) & 1u) != 0) {
        const std::uint32_t at = ge.reg(kAlphaTest);
        d.func = static_cast<std::int32_t>(at & 7u);
        d.ref = static_cast<std::int32_t>((at >> 8u) & 0xFFu);
        d.mask = static_cast<std::int32_t>((at >> 16u) & 0xFFu);
    }
    d.clamp_s = (wrap & 1u) != 0 ? 1 : 0;
    d.clamp_t = (wrap & 0x100u) != 0 ? 1 : 0;
    constexpr float min_holes = 0.02f;
    // Plants are tested against a high reference and blended too. Layers of the ground fade with blending alone, and the
    // game leaves a low alpha test on for plain surfaces, so neither of those counts, whatever their texture looks like.
    d.blended = (ge.reg(kAlphaBlendEnable) & 1u) != 0;
    d.fog_color = ge.reg(kFogColor);
    d.paint[0] = ge.reg(kBlendMode);
    d.paint[1] = ge.reg(kBlendFixedA);
    d.paint[2] = ge.reg(kBlendFixedB);
    d.paint[3] = ge.reg(kMaskRgb);
    d.paint[4] = (ge.reg(kAlphaTestEnable) & 1u) != 0 ? ge.reg(kAlphaTest) : 0xFFFFFFFFu;
    d.paint[5] = ge.reg(kTexFunc);
    d.paint[6] = (ge.reg(kTextureMapEnable) & 1u) | (ge.reg(kFogEnable) & 1u) << 1u | (ge.reg(kStencilTestEnable) & 1u) << 2u;
    // Much of the rock is blended too, with a few clear texels along its edges: only a texture that is mostly clear is air.
    d.translucent = d.blended && facts.holes >= 0.25f;
    d.has_holes = facts.holes >= min_holes;
    d.texture_hash = facts.texture_hash;
    d.zone = facts.zone;
    d.vertices = draw_vertices_;
    if (list_air_.count(d.texture_hash) != 0) d.listed = 1;
    else if (list_solid_.count(d.texture_hash) != 0) d.listed = 2;
    else if (list_cave_.count(d.texture_hash) != 0) d.listed = 3;
    d.holes = facts.holes;
    d.cutout = (d.func == 6 || d.func == 7) && d.ref >= 64 && (ge.reg(kAlphaBlendEnable) & 1u) != 0 &&
               facts.holes >= min_holes;
    draws_.push_back(d);
    like_ = d;
    like_known_ = true;
    // The game's light while it draws lit things: a directional light's position registers hold the direction towards
    // it, in the space the world matrix leads to.
    constexpr std::uint32_t light = 0;
    if ((ge.reg(0x17) & 1u) != 0 && (ge.reg(0x18u + light) & 1u) != 0) {
        const std::uint32_t r = 0x63u + 3u * light;
        const float x = gpu::float24(ge.reg(r)), y = gpu::float24(ge.reg(r + 1u)), z = gpu::float24(ge.reg(r + 2u));
        const auto &m = groups_[group_].view;
        light_[0] = m[0] * x + m[3] * y + m[6] * z;
        light_[1] = m[1] * x + m[4] * y + m[7] * z;
        light_[2] = m[2] * x + m[5] * y + m[8] * z;
        light_ok_ = true;
        // Its colours, and the fog's: they tell day from night.
        light_colours_[0] = ge.reg(0x5Cu);                 // the scene's ambient
        light_colours_[1] = ge.reg(0x8Fu + 3u * light);    // the light's ambient
        light_colours_[2] = ge.reg(0x90u + 3u * light);    // and diffuse
        light_colours_[3] = ge.reg(kFogColor);
    }
    return true;
}

void Planner::add_triangle(const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c) {
    Group &g = groups_[group_];
    Draw &draw = draws_.back();
    float corners[15], deep[3];
    float *out = corners, *depth = deep;
    // Bounds in locals: this runs for every triangle of the picture, and through the references each write made the
    // compiler read the matrices again. Four lanes (the last unused), so that it works x, y and z out at once.
    float view[4][4], axis[3][4], eye_low[4], eye_high[4], low[4], high[4];
    std::memcpy(view, g.view_lanes, sizeof view);
    std::memcpy(axis, g.axis_lanes, sizeof axis);
    const float origin[3] = {g.world[9], g.world[10], g.world[11]};
    for (std::size_t k = 0; k < 4; ++k) {
        eye_low[k] = low[k] = 1e30f;
        eye_high[k] = high[k] = -1e30f;
    }
    float fog_low = draw.fog_low, fog_high = draw.fog_high, alpha_low = draw.alpha_low, alpha_high = draw.alpha_high;
    for (const gpu::Vertex *p : {&a, &b, &c}) {
        const float q[3] = {p->world[0], p->world[1], p->world[2]};
        const float d[3] = {q[0] - origin[0], q[1] - origin[1], q[2] - origin[2]};
        float eye[4], along[4];
        for (std::size_t k = 0; k < 4; ++k) eye[k] = view[0][k] * q[0] + view[1][k] * q[1] + view[2][k] * q[2] + view[3][k];
        for (std::size_t k = 0; k < 4; ++k) along[k] = axis[0][k] * d[0] + axis[1][k] * d[1] + axis[2][k] * d[2];
        for (std::size_t k = 0; k < 4; ++k) {
            eye_low[k] = std::min(eye_low[k], eye[k]);
            eye_high[k] = std::max(eye_high[k], eye[k]);
            low[k] = std::min(low[k], along[k]);
            high[k] = std::max(high[k], along[k]);
        }
        std::copy(eye, eye + 3, out);
        out[3] = p->u;
        out[4] = p->v;
        out += 5;
        fog_low = std::min(fog_low, p->fog);
        fog_high = std::max(fog_high, p->fog);
        alpha_low = std::min(alpha_low, p->a);
        alpha_high = std::max(alpha_high, p->a);
        *depth++ = p->w > 0.0f ? (p->z / p->w * draw_vz_[0] + draw_vz_[1]) / 65535.0f : -1.0f;
    }
    vertices_.insert(vertices_.end(), corners, corners + 15);
    depths_.insert(depths_.end(), deep, deep + 3);
    for (std::size_t k = 0; k < 3; ++k) {
        g.eye_low[k] = std::min(g.eye_low[k], eye_low[k]);
        g.eye_high[k] = std::max(g.eye_high[k], eye_high[k]);
        g.low[k] = std::min(g.low[k], low[k]);
        g.high[k] = std::max(g.high[k], high[k]);
        draw.low[k] = std::min(draw.low[k], low[k]);
        draw.high[k] = std::max(draw.high[k], high[k]);
    }
    draw.fog_low = fog_low;
    draw.fog_high = fog_high;
    draw.alpha_low = alpha_low;
    draw.alpha_high = alpha_high;
    g.triangles += 1u;
    draw.count += 3u;
}

// ---------------------------------------------------------------- working them out

void Planner::forget_scenery() {
    seen_vertices_.clear();
    seen_ranges_.clear();
    seen_keys_.clear();
    seen_anchor_.clear();
    seen_built_ = false;
    seen_grew_ = false;
    seen_doubts_ = 0;
    known_.clear();
    left_now_.clear();
}

bool Planner::plan(std::uint32_t address, std::uint64_t frame, Plan &result) {
    frame_ = frame;
    result = Plan{};
    if (capture_frame_ != frame_ || draws_.empty() || vz_[0] == 0.0f) {
        pass_.valid = false;
        return false;
    }
    // The limits go up to the whole map, but past this the scenery would pass for one object and skip every rule made for it.
    const float largest = std::min(live_->shadow_max_object.load(std::memory_order_relaxed), 1000.0f);
    const float largest_piece = std::min(live_->shadow_max_piece.load(std::memory_order_relaxed), 1000.0f);
    bool whole_map = live_->shadow_whole_map.load(std::memory_order_relaxed);
    const auto casts = [&](const Group &g) { return g.skinned || g.size() <= largest; };

    // The scenery is the biggest group that is not skinned: its Y axis is the world's up. The hunter is the nearest skinned
    // group: the map is centred on it, so the sharpest shadows are where the player looks.
    const Group *stage = nullptr, *hunter = nullptr, *fallback = nullptr;
    float hunter_distance = 1e30f;
    const auto centre_of = [](const Group &g, float *out) {
        for (int k = 0; k < 3; ++k) out[k] = 0.5f * (g.eye_low[k] + g.eye_high[k]);
    };
    for (const Group &g : groups_) {
        if (g.triangles == 0) continue;
        if (!g.skinned && (stage == nullptr || g.triangles > stage->triangles)) stage = &g;
        float c[3];
        centre_of(g, c);
        const float distance = c[0] * c[0] + c[1] * c[1] + c[2] * c[2];
        if (g.skinned && distance < hunter_distance) {
            hunter_distance = distance;
            if (fallback == nullptr || distance <= hunter_distance) fallback = &g;
        }
    }
    skinned_.clear();
    skinned_groups_.clear();
    for (const Group &g : groups_) {
        if (g.triangles == 0 || !g.skinned) continue;
        skinned_.push_back({g.triangles, g.size()});
        skinned_groups_.push_back(&g);
    }
    if (const int found = hunter_finder_.find(skinned_); found >= 0) hunter = skinned_groups_[static_cast<std::size_t>(found)];
    if (hunter == nullptr) hunter = fallback; // only something big is around: the nearest, for where the map lies
    // The player's own map is for no monster: its shadow would be cut off at the map's edge.
    const bool own_map = hunter != nullptr && hunter->size() <= HunterFinder::kArmed;
    float center[3] = {0.0f, 0.0f, -reach_ * 0.5f};
    if (hunter != nullptr) centre_of(*hunter, center);

    // The sun: the game's light, kept above the horizon so that shadows do not stretch across the whole map.
    const auto normalize = [](float *v) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l < 1e-6f) return false;
        for (int k = 0; k < 3; ++k) v[k] /= l;
        return true;
    };
    const auto cross = [](const float *x, const float *y, float *out) {
        out[0] = x[1] * y[2] - x[2] * y[1];
        out[1] = x[2] * y[0] - x[0] * y[2];
        out[2] = x[0] * y[1] - x[1] * y[0];
    };
    float up_axis[3] = {0.0f, 1.0f, 0.0f};
    if (stage != nullptr) {
        const auto &v = stage->view;
        const float *a = stage->axis[1];
        up_axis[0] = v[0] * a[0] + v[3] * a[1] + v[6] * a[2];
        up_axis[1] = v[1] * a[0] + v[4] * a[1] + v[7] * a[2];
        up_axis[2] = v[2] * a[0] + v[5] * a[1] + v[8] * a[2];
        normalize(up_axis);
    }
    float dir[3] = {up_axis[0] * 0.8f + 0.6f, up_axis[1] * 0.8f, up_axis[2] * 0.8f};
    if (light_ok_) std::copy(light_, light_ + 3, dir);
    if (!normalize(dir)) return false;
    // Night: the fog goes dark on the hunting grounds. Indoors in the village it is dark too, by day as well.
    if (light_ok_ && zone_ >= 0) {
        const std::uint32_t fog = light_colours_[3];
        const bool dark_fog = std::max({fog & 0xFFu, fog >> 8u & 0xFFu, fog >> 16u & 0xFFu}) <= 0x44u;
        const std::string &zone_name = zone_names_[static_cast<std::size_t>(zone_)];
        // Closed zones have the same fog by day and by night: the time stays what it was in the zone before.
        const bool says_nothing = zone_name == "areas/hunting/desert/area4" || zone_name == "areas/hunting/desert/area6" || zone_name == "areas/hunting/desert/area10" || zone_name == "areas/hunting/jungle/area6" || zone_name == "areas/hunting/jungle/area7" || zone_name == "areas/hunting/jungle/area8" || zone_name == "areas/hunting/jungle/area9";
        // A new zone's fog comes a moment before the zone is known, while the old one is still named: it has to last.
        const bool hunting = zone_name.rfind("areas/hunting/", 0) == 0;
        const bool camp = zone_name.size() >= 5u && zone_name.compare(zone_name.size() - 5u, 5u, "/base") == 0;
        if (!hunting) night_settled_ = false;
        const bool night_now = dark_fog && hunting;
        night_pictures_ = !says_nothing && !(night_settled_ && !camp) && night_now != night_ ? night_pictures_ + 1 : 0;
        if (night_pictures_ >= 60) {
            night_ = night_now;
            night_pictures_ = 0;
        }
        // The camp's fog says for the whole map; elsewhere only until the camp has been seen, as when a hunt starts away from it.
        if (camp && night_pictures_ == 0) night_settled_ = true;
    }
    // The zones where the game's own light stands straight up: a bearing of their own, in the scenery's frame.
    if (stage != nullptr) {
        const auto &v = stage->view;
        const float *c = stage->axis[2];
        const float south[3] = {v[0] * c[0] + v[3] * c[1] + v[6] * c[2], v[1] * c[0] + v[4] * c[1] + v[7] * c[2], v[2] * c[0] + v[5] * c[1] + v[8] * c[2]};
        // The fortress's zone 6, the old swamp's zones 5 and 10 (its zone 6 is taken for 10) and most of the old volcano: the game's light
        // stands straight up, or straight down, its bearing shakes from picture to picture and the map with it. A bearing of their own
        // there, a hair off straight up, that holds still.
        static constexpr const char *kStraightUp[] = {"areas/hunting/fortress/area6",    "areas/hunting/old_swamp/area5",
                                                      "areas/hunting/old_swamp/area10",  "areas/hunting/old_volcano/base",
                                                      "areas/hunting/old_volcano/area1", "areas/hunting/old_volcano/area3",
                                                      "areas/hunting/old_volcano/area4", "areas/hunting/old_volcano/area5",
                                                      "areas/hunting/old_volcano/area8"};
        if (zone_ >= 0 && std::find(std::begin(kStraightUp), std::end(kStraightUp), zone_names_[static_cast<std::size_t>(zone_)]) != std::end(kStraightUp)) {
            const float along = south[0] * up_axis[0] + south[1] * up_axis[1] + south[2] * up_axis[2];
            float flat[3] = {south[0] - along * up_axis[0], south[1] - along * up_axis[1], south[2] - along * up_axis[2]};
            if (normalize(flat)) {
                const float lift = std::sin(89.0f * 0.0174533f), across = std::cos(89.0f * 0.0174533f);
                for (int k = 0; k < 3; ++k) dir[k] = flat[k] * across + up_axis[k] * lift;
            }
        }
    }
    const float height = dir[0] * up_axis[0] + dir[1] * up_axis[1] + dir[2] * up_axis[2];
    // What the game's list says for the zone: the sun's height and turn, and how dark.
    float sun_height = -1.0f;
    float zone_darkness = -1.0f;
    float sun_turn = 0.0f;
    if (zone_ >= 0) {
        const std::string zone = (night_ ? "night:" : "") + zone_names_[static_cast<std::size_t>(zone_)];
        for (const auto &[name, sun] : live_->shadow_zone_suns) {
            if (name != zone) continue;
            sun_height = sun[0];
            zone_darkness = sun[1];
            sun_turn = sun[2];
        }
    }
    // A height asked for is taken as it is, low or high. Otherwise the game's, kept from lying too low.
    const bool sun_placed = sun_height >= 0.0f;
    const float lowest = std::sin((sun_placed ? sun_height : min_elevation_) * 0.0174533f);
    if (sun_placed || height < lowest) {
        float flat[3] = {dir[0] - height * up_axis[0], dir[1] - height * up_axis[1], dir[2] - height * up_axis[2]};
        if (normalize(flat)) {
            const float across = std::sqrt(1.0f - lowest * lowest);
            for (int k = 0; k < 3; ++k) dir[k] = flat[k] * across + up_axis[k] * lowest;
        } else {
            std::copy(up_axis, up_axis + 3, dir);
        }
    }
    // Around the world's up: its height stays.
    if (sun_turn > 0.0f) {
        const float angle = sun_turn * 0.0174533f, c = std::cos(angle), s = std::sin(angle);
        const float along = dir[0] * up_axis[0] + dir[1] * up_axis[1] + dir[2] * up_axis[2];
        float side[3];
        cross(up_axis, dir, side);
        for (int k = 0; k < 3; ++k) dir[k] = dir[k] * c + side[k] * s + up_axis[k] * along * (1.0f - c);
        normalize(dir);
    }
    // The map's axes follow the world (its up and the sun), not the camera, so that shadows do not swim when the camera turns.
    float right[3], up[3];
    cross(up_axis, dir, right);
    if (!normalize(right)) {
        const float helper[3] = {std::fabs(dir[1]) < 0.9f ? 0.0f : 1.0f, std::fabs(dir[1]) < 0.9f ? 1.0f : 0.0f, 0.0f};
        cross(helper, dir, right);
        normalize(right);
    }
    cross(dir, right, up);
    // On whole texels of the map, so that shadows of still objects do not swim while the hunter walks.
    const float texel = 2.0f * reach_ / static_cast<float>(size_);
    float along_right = 0.0f, along_up = 0.0f, along_dir = 0.0f, world_right = 0.0f, world_up = 0.0f;
    float world_origin[3] = {};
    if (stage != nullptr) { // the point of the world that stays put: the grid of texels hangs from it
        const auto &v = stage->view;
        const auto &w = stage->world;
        for (int k = 0; k < 3; ++k) world_origin[k] = v[k] * w[9] + v[3 + k] * w[10] + v[6 + k] * w[11] + v[9 + k];
    }
    for (int k = 0; k < 3; ++k) {
        along_right += center[k] * right[k];
        along_up += center[k] * up[k];
        along_dir += center[k] * dir[k];
        world_right += world_origin[k] * right[k];
        world_up += world_origin[k] * up[k];
    }
    along_right = std::floor((along_right - world_right) / texel) * texel + world_right;
    along_up = std::floor((along_up - world_up) / texel) * texel + world_up;
    for (int k = 0; k < 3; ++k) center[k] = right[k] * along_right + up[k] * along_up + dir[k] * along_dir;

    // Plants and trees are often drawn with the scenery's own matrix, so the scenery's group is looked at piece by piece.
    // A solid draw counts when it is small and slender (a trunk, a post): the terrain is cut into small draws too, but those
    // are wide. A cut-out counts
    // triangle by triangle, because one draw can hold the plants of a whole area; huge or lying ones are overlays on the ground.
    // The sky and the backdrops are huge objects of very few triangles (measured: 40 to 480 over 65000 to 98000 units, when the
    // terrain has about 9000), so they neither cast nor shade. The mountains far around the map stay out of the map of shadows:
    // nothing farther from the hunter than the map is wide casts.
    const auto backdrop = [](const Group &g) {
        return !g.skinned && g.size() > 5000.0f && static_cast<float>(g.triangles) < 0.02f * g.size();
    };
    // A draw that encloses the camera is a shell of the sky or of the air (a sandstorm): it does not depend on how many triangles
    // it has. The same goes for a single huge draw of very few triangles.
    const auto shell_by_shape = [&](const Draw &d) {
        if (d.size() <= 5000.0f) return false;
        if (static_cast<float>(d.count / 3u) < 0.01f * d.size()) return true;
        const float *x = vertices_.data() + static_cast<std::size_t>(d.first) * 5u;
        float low[3] = {x[0], x[1], x[2]}, high[3] = {x[0], x[1], x[2]};
        for (std::uint32_t v = 1; v < d.count; ++v) {
            const float *p = x + static_cast<std::size_t>(v) * 5u;
            for (int k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], p[k]);
                high[k] = std::max(high[k], p[k]);
            }
        }
        return low[0] < 0.0f && high[0] > 0.0f && low[1] < 0.0f && high[1] > 0.0f && low[2] < 0.0f && high[2] > 0.0f;
    };
    // Mist and fog in the air: what the game's list names, and textures that are mostly clear. Rock can be a single opaque
    // triangle too, so no shape tells them apart.
    // Zones 6 and 8 of the volcano: what only adds light is mist, however opaque it comes near as it drifts, or the glow in the
    // sky around the peak, cut into pieces that do not look like a shell.
    const bool adding_light_is_air = zone_ >= 0 && (zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/volcano/area6" ||
                                                           zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/volcano/area8");
    // The jungle's camp: the mountain over its waterfall is drawn blended and tall, and the waterfall's water fades to nothing at
    // its edges. Air there: they neither cast nor take the shade. Not what adds light over the ground.
    if (zone_ >= 0 && zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/jungle/base") {
        for (Draw &d : draws_) {
            if (d.listed == 0 && d.blended && !d.cutout && !groups_[d.group].skinned && d.paint[0] != 0xA2u &&
                (d.height() >= 1500.0f || d.alpha_low < 16.0f)) {
                d.listed = 1;
            }
        }
    }
    const auto air = [adding_light_is_air](const Draw &d) {
        if (d.listed == 1 || (adding_light_is_air && d.paint[0] == 0xA2u)) return true;
        // Fading out along their own vertices is what shapes floating in the air do; rock stays opaque. Leaves are left to their cut-outs.
        const bool fades = d.blended && !d.cutout && d.holes >= 0.02f && d.alpha_low < 200.0f;
        // See-through all over, like the haze some maps hang right in front of the camera.
        const bool thin = d.blended && !d.cutout && d.alpha_high < 200.0f;
        return d.listed < 2 && (d.translucent || fades || thin);
    };
    // Zone 6 of the fortress: its sheets of mist in the air write their depth where they are clear, and the mountain seen through
    // them lost its shade. What is air there is drawn without depth from the next picture on, for as long as the zone lasts.
    if (air_zone_ != zone_) {
        air_textures_.clear();
        air_zone_ = zone_;
    }
    if (zone_ >= 0 && zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/fortress/area6") {
        for (const Draw &d : draws_) {
            if (d.count != 0 && d.blended && d.texture_hash != 0 && !groups_[d.group].skinned && air(d)) air_textures_.insert(d.texture_hash);
        }
    }
    // The ground: flat pieces overlap a little, with thin upright strips along their seams, and each would cast a thin line on
    // the next. So what lies low and is flat or a strip does not cast. High up the same shapes are ledges and tops of rock,
    // which must, or their shadows have holes. Low means up to a little above the hunter's feet.
    const auto height_of = [&](const float *p) { return p[0] * up_axis[0] + p[1] * up_axis[1] + p[2] * up_axis[2]; };
    float feet = height_of(center) - 200.0f;
    if (hunter != nullptr) {
        feet = 1e30f;
        for (int c = 0; c < 8; ++c) {
            const float corner[3] = {(c & 1) != 0 ? hunter->eye_low[0] : hunter->eye_high[0], (c & 2) != 0 ? hunter->eye_low[1] : hunter->eye_high[1],
                                     (c & 4) != 0 ? hunter->eye_low[2] : hunter->eye_high[2]};
            feet = std::min(feet, height_of(corner));
        }
    }
    // Fixed for the whole zone, as a height in the world: following the hunter, the same walls would change sides as he walks up
    // and down a slope, and buildings would change shade.
    if (zone_ >= 0) {
        const float origin_height = height_of(world_origin);
        // Zone 2 of the snowy mountains has two floors far apart: walking up to the other, its ground is taken again (and what
        // was kept of the scenery, measured from the old one, goes). A slope never comes near that much.
        const bool two_floors = zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/snowy_mountains/area2";
        const bool other_floor = two_floors && floor_zone_ == zone_ && hunter != nullptr &&
                                 std::fabs(feet - origin_height - floor_) > 500.0f;
        if (floor_zone_ != zone_ || other_floor) {
            if (other_floor) forget_scenery();
            floor_zone_ = zone_;
            floor_ = feet - origin_height;
        }
        feet = floor_ + origin_height;
    }
    // The sky is cut into pieces, and those too small to look like a shell have the texture of the ones that do. High up, that
    // says what they are: a single triangle of sky over a cave is otherwise just like one of rock.
    std::unordered_set<std::uint64_t> sky_textures;
    for (const Draw &d : draws_) {
        if (d.count != 0 && d.listed != 2 && !groups_[d.group].skinned && shell_by_shape(d)) sky_textures.insert(d.texture_hash);
    }
    // The painted background: where the scenery has fog, the game leaves it out here, the distance being in the picture already.
    // Water goes without too, but it is drawn with another alpha test. Pieces of the background match what is around them, and
    // only a shadow would give them away.
    std::uint32_t with_fog = 0u, without_fog = 0u;
    for (const Draw &d : draws_) {
        if (d.count == 0 || groups_[d.group].skinned) continue;
        ((d.paint[6] & 2u) != 0 ? with_fog : without_fog) += d.count / 3u;
    }
    const bool scenery_has_fog = with_fog > 4u * without_fog;
    const bool desert_walls = zone_ >= 0 && (zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/desert/area3" ||
                                                                     zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/desert/area7" ||
                                                                     zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/desert/area9");
    // The jungle's zone 7, by day and by night: its white walls.
    const bool jungle_walls = zone_ >= 0 && zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/jungle/area7";
    const bool walls_look_like_sky = desert_walls || jungle_walls || (zone_ >= 0 && (zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/volcano/area3" ||
                                                           zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/tower_1_2/area1" ||
                                                           zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/old_jungle/area8" ||
                                                           zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/volcano/area4" ||
                                                           zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/volcano/area5" ||
                                                           zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/volcano/area6" ||
                                                           zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/forestandhills/area6" ||
                                                           zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/fortress/area6"));
    const bool air_reaches_ground = zone_ >= 0 && (zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/jungle/area8" ||
                                                          zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/old_jungle/area7" ||
                                                          zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/volcano/area8");
    const auto background = [&](const Draw &d) {
        if (!scenery_has_fog || (d.paint[6] & 3u) != 1u || (d.paint[4] & 0xFFFFu) != 0x8007u || d.listed == 2 || d.size() < 500.0f || groups_[d.group].skinned) return false;
        // The bed of the sea goes without fog as well, and that lies under the hunter's feet.
        for (std::uint32_t v = d.first; v < d.first + d.count; ++v) {
            if (height_of(vertices_.data() + static_cast<std::size_t>(v) * 5u) >= feet) return true;
        }
        return false;
    };
    const auto shell = [&](const Draw &d) {
        if (walls_look_like_sky) return false; // walls, however big: they take the sun as any other
        if (shell_by_shape(d) || background(d)) return true;
        if (d.listed == 2 || sky_textures.count(d.texture_hash) == 0) return false;
        for (std::uint32_t v = d.first; v < d.first + d.count; ++v) {
            if (height_of(vertices_.data() + static_cast<std::size_t>(v) * 5u) < feet + 1000.0f) return false;
        }
        return true;
    };
    const auto strip_or_flat = [&](const float *t) { // 0: neither, 1: a seam, 2: lying flat
        const float e0[3] = {t[5] - t[0], t[6] - t[1], t[7] - t[2]}, e1[3] = {t[10] - t[0], t[11] - t[1], t[12] - t[2]};
        float n[3];
        cross(e0, e1, n);
        const float twice_area = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (!normalize(n)) return 0;
        const float upright = std::fabs(n[0] * up_axis[0] + n[1] * up_axis[1] + n[2] * up_axis[2]);
        if (upright > 0.85f) return 2;
        float longest = 0.0f;
        for (int i = 0; i < 3; ++i) {
            const float *p = t + 5 * i, *q = t + 5 * ((i + 1) % 3);
            longest = std::max(longest, (q[0] - p[0]) * (q[0] - p[0]) + (q[1] - p[1]) * (q[1] - p[1]) + (q[2] - p[2]) * (q[2] - p[2]));
        }
        // A seam is thin whichever way it lies: measured across, not by how much it rises, which a row of a low wall shares. Or
        // long for how thin it is, like the strips along the sand: those of a wall are nowhere near that stretched.
        const float length = std::max(std::sqrt(longest), 1.0f), across = twice_area / length;
        return upright < 0.5f && (across < 40.0f || across < 0.12f * length) ? 1 : 0;
    };
    // The map's hidden walls: upright sheets that go down under the sand, seen only where the ground cuts them. Shading one would
    // draw a line along that cut. Rock stands on the ground: these reach well below the hunter's feet.
    // Only zones 2, 5 and 7 of the desert and zone 2 of the snowy mountains have them. Elsewhere a low upright wall seen from above is a cliff (the forest and hills' zone 6
    // has white ones), and takes the side shade.
    const bool buried_walls_here = zone_ >= 0 && (zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/desert/area2" ||
                                                         zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/desert/area5" ||
                                                         zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/desert/area7" ||
                                                         zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/snowy_mountains/area2");
    const auto buried_wall = [&](const float *t) {
        if (!buried_walls_here) return false;
        const float e0[3] = {t[5] - t[0], t[6] - t[1], t[7] - t[2]}, e1[3] = {t[10] - t[0], t[11] - t[1], t[12] - t[2]};
        float n[3];
        cross(e0, e1, n);
        return normalize(n) && std::fabs(n[0] * up_axis[0] + n[1] * up_axis[1] + n[2] * up_axis[2]) < 0.35f &&
               std::max({height_of(t), height_of(t + 5), height_of(t + 10)}) < feet + 400.0f &&
               std::min({height_of(t), height_of(t + 5), height_of(t + 10)}) < feet - 150.0f;
    };
    // Sand and gentle slopes low down: the game's own shading stays, and layers of ground over them would cut any shade drawn here.
    const auto low_ground = [&](const float *t) {
        return std::max({height_of(t), height_of(t + 5), height_of(t + 10)}) < feet + 400.0f;
    };
    const float cast_limit = 18000.0f; // a fixed distance: the backdrops around the map begin about here
    const auto near_enough = [&](const Draw &d) {
        const float *x = vertices_.data() + static_cast<std::size_t>(d.first) * 5u;
        float low[3] = {x[0], x[1], x[2]}, high[3] = {x[0], x[1], x[2]};
        for (std::uint32_t v = 1; v < d.count; ++v) {
            const float *p = x + static_cast<std::size_t>(v) * 5u;
            for (int k = 0; k < 3; ++k) {
                low[k] = std::min(low[k], p[k]);
                high[k] = std::max(high[k], p[k]);
            }
        }
        float gap = 0.0f;
        for (int k = 0; k < 3; ++k) {
            const float g = std::max({low[k] - center[k], center[k] - high[k], 0.0f});
            gap += g * g;
        }
        return gap <= cast_limit * cast_limit;
    };
    // Inside a cave the sun does not count, and only objects cast. The game's list of textures says where that is.
    bool cave_textures = false;
    for (const Draw &d : draws_) cave_textures = cave_textures || (d.listed == 3 && d.count != 0 && d.target == address);
    const auto scene_now = std::chrono::steady_clock::now();
    const bool after_a_pause = paused(scene_now);
    last_scene_ = scene_now;
    if (after_a_pause) {
        blob_corners_.clear(); // a load: the texture where the round shadows are may be another map's now
        piece_sides_.clear(); // and the walls' sides start again, once the camera has settled
        piece_sides_since_ = frame_;
    }
    // Where the game is: the zone with the largest share of its own textures on the screen, once that has held for a while. Not
    // the one with the most triangles: a zone with few textures of its own loses to a neighbour it shares its pieces with.
    zone_seen_.clear();
    for (const Draw &d : draws_) {
        if (d.zone >= 0 && d.target == address) zone_seen_.emplace_back(d.zone, d.texture_hash);
    }
    std::sort(zone_seen_.begin(), zone_seen_.end());
    zone_seen_.erase(std::unique(zone_seen_.begin(), zone_seen_.end()), zone_seen_.end());
    zone_triangles_.assign(zone_names_.size(), 0u);
    for (const auto &[zone, hash] : zone_seen_) ++zone_triangles_[static_cast<std::size_t>(zone)];
    // A map's "base" folder may also hold what its zones share, so it only counts when nothing of a numbered zone is on the screen.
    int zone_now = -1;
    float zone_share = 0.0f;
    for (int pass = 0; pass < 2 && zone_now < 0; ++pass) {
        for (std::size_t i = 0; i < zone_triangles_.size(); ++i) {
            const std::string &name = zone_names_[i];
            const bool base = name.size() > 5u && name.compare(name.size() - 5u, 5u, "/base") == 0;
            if (base != (pass == 1) || zone_triangles_[i] == 0u) continue;
            const float share = static_cast<float>(zone_triangles_[i]) / static_cast<float>(std::max(1, zone_totals_[i]));
            if (share > zone_share) {
                zone_share = share;
                zone_now = static_cast<int>(i);
            }
        }
    }
    // The camps' textures show in the zones around them, so a numbered zone comes first. Not a stray texture of another map, though:
    // the jungle's camp, with 23 of its 25, shows 2 of the desert's zone 1.
    if (zone_now >= 0 && zone_share < 0.3f) {
        for (std::size_t i = 0; i < zone_triangles_.size(); ++i) {
            const std::string &name = zone_names_[i];
            const bool base = name.size() > 5u && name.compare(name.size() - 5u, 5u, "/base") == 0;
            const float share = static_cast<float>(zone_triangles_[i]) / static_cast<float>(std::max(1, zone_totals_[i]));
            if (base && share >= 0.5f && share > zone_share) {
                zone_share = share;
                zone_now = static_cast<int>(i);
            }
        }
    }
    // Caves of one map share textures, and the pack keeps those with one of them, so a zone can look like a poor match for another:
    // the swamp's zone 7 shows 9 of 14 of zone 3's. It does show a good part of its own, though, which zone 3 itself never does.
    if (zone_now >= 0 && zone_share < 0.8f && zone_names_[static_cast<std::size_t>(zone_now)].find("/hunting/") != std::string::npos) {
        const std::string &best = zone_names_[static_cast<std::size_t>(zone_now)];
        const std::string map = best.substr(0, best.rfind('/') + 1u);
        float rival_share = 0.0f;
        int rival = -1;
        for (std::size_t i = 0; i < zone_triangles_.size(); ++i) {
            const std::string &name = zone_names_[i];
            if (static_cast<int>(i) == zone_now || name.compare(0, map.size(), map) != 0 || name.find("/base") != std::string::npos) continue;
            const float share = static_cast<float>(zone_triangles_[i]) / static_cast<float>(std::max(1, zone_totals_[i]));
            // Only a zone much smaller than the winner: those are the ones the pack left with few textures of their own.
            if (zone_triangles_[i] >= 2u && share >= 0.4f && share > rival_share &&
                2 * zone_totals_[i] <= zone_totals_[static_cast<std::size_t>(zone_now)]) {
                rival_share = share;
                rival = static_cast<int>(i);
            }
        }
        if (rival >= 0) {
            zone_now = rival;
            zone_share = rival_share;
        }
    }
    if (zone_now == zone_) {
        zone_votes_ = 0;
    } else if (zone_now >= 0) {
        zone_votes_ = zone_now == zone_next_ ? zone_votes_ + 1 : 1;
        zone_next_ = zone_now;
        // Zones load behind a moment with no 3D at all: what comes after it is a new zone, and showing the old one's shadows
        // until it is sure would flash. While the game plays on, it has to hold for a while.
        if (zone_votes_ >= 15 || after_a_pause) {
            blob_corners_.clear(); // each map has its own texture where the round shadows are
            zone_ = zone_now;
            zone_votes_ = 0;
        }
    }
    if (zone_ >= 0) {
        const auto &caves = live_->shadow_cave_zones;
        if (std::find(caves.begin(), caves.end(), zone_names_[static_cast<std::size_t>(zone_)]) != caves.end()) cave_textures = true;
    }
    // The size limits follow: nothing but characters and monsters in a cave, everything out of one.
    const bool treat_as_cave = cave_textures;
    if (const bool in_cave = treat_as_cave; in_cave != sliders_in_cave_) {
        sliders_in_cave_ = in_cave;
        live_->shadow_max_object = in_cave ? 30.0f : 39450.0f;
        live_->shadow_max_piece = in_cave ? 0.0f : 39450.0f;
    }
    if (treat_as_cave) whole_map = false;
    ranges_.clear();
    const auto triangle_casts = [&](const float *t, bool listed) {
        float e[3][3], longest = 0.0f;
        for (int i = 0; i < 3; ++i) {
            const float *p = t + 5 * i, *q = t + 5 * ((i + 1) % 3);
            for (int k = 0; k < 3; ++k) e[i][k] = q[k] - p[k];
            longest = std::max(longest, e[i][0] * e[i][0] + e[i][1] * e[i][1] + e[i][2] * e[i][2]);
        }
        if (std::sqrt(longest) > largest) return false;
        float n[3];
        cross(e[0], e[1], n);
        // Lying flat is an overlay on the ground, unless the list says otherwise (leaves that float, like lily pads).
        return listed || !normalize(n) || std::fabs(n[0] * up_axis[0] + n[1] * up_axis[1] + n[2] * up_axis[2]) < 0.95f;
    };
    // Zones 4, 5 and 6 of the swamp: their lily pads lie flat, and their texture does not stay the same from one game to the next.
    bool lily_pads_float = false;
    if (zone_ >= 0) {
        const std::string &zone_name = zone_names_[static_cast<std::size_t>(zone_)];
        lily_pads_float = zone_name == "areas/hunting/swamp/area4" || zone_name == "areas/hunting/swamp/area5" || zone_name == "areas/hunting/swamp/area6";
    }
    // The jungle's camp: its waterfall is see-through water fading to nothing at its edges, and it cast as if it were rock.
    const bool water_fades = zone_ >= 0 && zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/jungle/base";
    for (std::uint32_t i = 0; i < draws_.size(); ++i) {
        const Draw &d = draws_[i];
        if (d.count == 0 || d.target != address) continue;
        // However small: nothing in the air casts. Cut-outs count as air by how clear they are, as leaves do, and those must.
        if (air(d) && !groups_[d.group].skinned && (!d.cutout || d.listed == 1)) continue;
        if (water_fades && d.blended && d.alpha_low < 16.0f && !groups_[d.group].skinned) continue;
        if (!whole_map) {
            // Characters and what the hunter carries, and nothing else: no plants, no objects.
            const Group &g = groups_[d.group];
            bool carried = false;
            if (hunter != nullptr && !g.skinned && !d.cutout && g.size() <= 400.0f) {
                float a[3], b[3];
                centre_of(*hunter, a);
                centre_of(g, b);
                const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
                carried = dx * dx + dy * dy + dz * dz < 350.0f * 350.0f;
            }
            if (g.skinned || carried) ranges_.push_back({i, d.first, d.count});
            continue;
        }
        if (!d.cutout) {
            // Blended draws that stand up are scenery fading into the distance; flat ones are layers over the ground.
            const Group &g = groups_[d.group];
            if (g.skinned || casts(g)) {
                ranges_.push_back({i, d.first, d.count});
            } else if (!backdrop(g) && !air(d) && !shell(d) && near_enough(d)) {
                const std::uint32_t start = static_cast<std::uint32_t>(vertices_.size() / 5u);
                for (std::uint32_t v = 0; v + 3u <= d.count; v += 3u) {
                    const std::size_t at = (static_cast<std::size_t>(d.first) + v) * 5u;
                    const float *t = vertices_.data() + at;
                    // Flat pieces and strips of ground, which overlap, would cast along their seams.
                    // Rock the game's list names is never ground, however low and flat. And what stands up, as a trunk's sides do, is
                    // no seam: those run along the ground.
                    if (d.listed != 2 && low_ground(t) && strip_or_flat(t) != 0 && !(d.size() <= largest_piece && d.height() >= 1.5f * d.width())) continue;
                    vertices_.resize(vertices_.size() + 15u);
                    std::copy_n(vertices_.begin() + static_cast<std::ptrdiff_t>(at), 15, vertices_.end() - 15);
                }
                const std::uint32_t added = static_cast<std::uint32_t>(vertices_.size() / 5u) - start;
                if (added != 0) ranges_.push_back({i, start, added});
            }
        } else if (casts(groups_[d.group]) || (!d.cutout && d.size() <= largest_piece && d.height() >= 1.5f * d.width())) {
            ranges_.push_back({i, d.first, d.count});
        } else if (d.cutout) {
            // The triangles that pass go after the picture's own vertices.
            const std::uint32_t start = static_cast<std::uint32_t>(vertices_.size() / 5u);
            for (std::uint32_t v = 0; v + 3u <= d.count; v += 3u) {
                const std::size_t at = (static_cast<std::size_t>(d.first) + v) * 5u;
                if (!triangle_casts(vertices_.data() + at, d.listed == 2 || lily_pads_float)) continue;
                vertices_.resize(vertices_.size() + 15u);
                std::copy_n(vertices_.begin() + static_cast<std::ptrdiff_t>(at), 15, vertices_.end() - 15);
            }
            const std::uint32_t added = static_cast<std::uint32_t>(vertices_.size() / 5u) - start;
            if (added != 0) ranges_.push_back({i, start, added});
        }
    }

    // The surfaces turned away from the sun, from the triangles the camera sees: each normal is turned towards the camera, and
    // points the triangles share average theirs, so that the shade follows the shape instead of showing every face.
    // Working this out is slow and what it finds hardly changes: for a few flips the same triangles just move with the camera.
    const auto four_by_four = [](const std::array<float, 12> &m) {
        return interpolation::Matrix{m[0], m[1], m[2], 0.0f, m[3], m[4], m[5], 0.0f, m[6], m[7], m[8], 0.0f, m[9], m[10], m[11], 1.0f};
    };
    const interpolation::Matrix stage_eye = stage != nullptr ? interpolation::multiply(four_by_four(stage->view), four_by_four(stage->world)) : interpolation::Matrix{};
    float facing_motion[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    bool facing_reused = false;
    interpolation::Matrix facing_inverse{};
    // Never another zone's: kept on into the next, the last zone's side shade lay over the new one until it was worked out
    // again (the farm coming from the village, its rocks shaded one way and then the other).
    if (after_a_pause || facing_zone_ != zone_) facing_reusable_ = false;
    if (whole_map && stage != nullptr && facing_reusable_ && facing_age_ < facing_flips() && interpolation::affine_inverse(facing_eye_, facing_inverse)) {
        const interpolation::Matrix m = interpolation::multiply(stage_eye, facing_inverse);
        const float moved = std::sqrt(m[12] * m[12] + m[13] * m[13] + m[14] * m[14]);
        float turned = 0.0f;
        for (std::size_t k = 0; k < 3; ++k) turned += (m[k] * facing_dir_[0] + m[4 + k] * facing_dir_[1] + m[8 + k] * facing_dir_[2]) * dir[k];
        // Which side of a piece is out was told partly by where the camera stood: once it has gone elsewhere (down a slope and
        // back up), the kept shade would sit on the wrong side of roofs for the seconds the buffer lasts.
        const float scale = std::max(std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]), 1e-6f);
        // And worked out again as soon as the moment after a zone came is over: from then on the walls keep their sides.
        const bool settled_since = sides_built_settling_ && frame_ - piece_sides_since_ >= kSidesSettle;
        const bool still = moved < 500.0f && (m[0] + m[5] + m[10]) / scale > 1.0f + 2.0f * facing_turn() && // and turned under 10 degrees
                           !settled_since;
        const bool fits = moved < 4000.0f && turned > 0.9999f && still;
        if (fits || left_known_ != 0u) {
            facing_reused = true;
            // Left out this flip's known pieces, so kept once more; worked out again on the next (the sun turned, as it does
            // a flip after a zone comes: kept on, the side shade was the last sun's until it was due).
            if (!fits) facing_age_ = facing_flips();
            for (std::size_t c = 0; c < 4; ++c) {
                for (std::size_t k = 0; k < 3; ++k) facing_motion[3 * c + k] = m[4 * c + k];
            }
        }
    }
    if (facing_reused) ++facing_age_;
    const int next_map = facing_reused ? facing_held_ : 1 - facing_held_;
    if (!facing_reused) facing_.clear();
    if (whole_map && !facing_reused) {
        normals_.clear();
        points_.clear();
        std::vector<std::uint32_t> &points = sources_;
        constexpr std::uint32_t kUnknown = ~0u;
        points.assign(vertices_.size() / 5u, kUnknown);
        // Points are told apart by where they are in the world, not by their memory: the scenery is cut into pieces that do not
        // share vertices, and each piece would show its own edge otherwise.
        const auto point_of = [&](std::uint32_t vertex) { // three times its number, which is where its normal is; looked up once
            if (points[vertex] != kUnknown) return points[vertex];
            const float *p = vertices_.data() + static_cast<std::size_t>(vertex) * 5u;
            const float d[3] = {p[0] - world_origin[0], p[1] - world_origin[1], p[2] - world_origin[2]};
            const auto cell = [&](const float *axis) {
                const float along = d[0] * axis[0] + d[1] * axis[1] + d[2] * axis[2];
                return static_cast<std::uint64_t>(static_cast<std::int64_t>(std::floor(along / 6.0f + 0.5f)) & 0x1FFFFF);
            };
            const std::uint64_t key = (cell(right) << 42u) | (cell(up) << 21u) | cell(dir);
            std::uint32_t &known = points_[key | 1ull << 63u]; // 0: new; the map's keys are never 0
            if (known == 0u) {
                normals_.insert(normals_.end(), 3u, 0.0f);
                known = static_cast<std::uint32_t>(normals_.size() / 3u);
            }
            return points[vertex] = (known - 1u) * 3u;
        };
        // Rock the game's list names is never a buried wall, and neither is a piece that rises well over the ground: a face of rock is
        // cut into triangles, and its lower one looks like a buried wall while its upper one shows what it is part of.
        // Thin strips along the seams of the ground. Up on a rock the same shape is a long triangle of its face, and must take the shade.
        const auto seam = [&](const Draw &d, const float *t) { return d.listed != 2 && low_ground(t) && strip_or_flat(t) == 1; };
        const auto may_be_buried = [&](const Draw &d) {
            if (d.listed == 2) return false;
            for (std::uint32_t v = d.first; v < d.first + d.count; ++v) {
                if (height_of(vertices_.data() + static_cast<std::size_t>(v) * 5u) >= feet + 400.0f) return false;
            }
            return true;
        };
        const auto solid = [&](const Draw &d) {
            const Group &g = groups_[d.group];
            // A shell on the list takes the shade too (it shows through gaps in a wall), but it still casts nothing.
            // A cut-out with few holes (rock with a ragged edge, as at the mouth of the volcano camp's cave) takes it too, only where
            // the piece itself shows: leaves and plants, mostly holes, stay out.
            return d.count != 0 && d.target == address && (!d.cutout || (d.holes < 0.3f && !d.translucent)) && !air(d) && !g.skinned &&
                   !backdrop(g) && (!shell(d) || d.listed == 2);
        };
        solid_.resize(draws_.size());
        for (std::size_t i = 0; i < draws_.size(); ++i) solid_[i] = solid(draws_[i]) ? 1 : 0;
        const auto is_solid = [&](const Draw &d) { return solid_[static_cast<std::size_t>(&d - draws_.data())] != 0; };
        // Which side of a triangle is the outside. A piece of the scenery keeps the order of its corners, so the same order means the
        // same side all over it. Turned to the camera triangle by triangle instead, the faces it cannot see (the back of a mound)
        // turned upside down and bent the light of their neighbours as it walked and turned (zone 8 of the forest and hills). A
        // piece that lies mostly flat is ground, its outside up, wherever the camera is; but for a roof or the underside of an arch:
        // hanging above the camera, and showing it clearly the side that faces down. A piece that is mostly upright: see below.
        const auto outside = [&](const Draw &d) {
            const bool ordered = zone_order_ == 1 || zone_order_ == -1; // told already (below): then only a flat piece is judged here
            float facing_up = 0.0f, total = 0.0f, height = 0.0f, to_camera = 0.0f;
            for (std::uint32_t v = d.first; v + 3u <= d.first + d.count; v += 3u) {
                const float *a = vertices_.data() + static_cast<std::size_t>(v) * 5u, *b = a + 5, *c = a + 10;
                const float e0[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e1[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                float n[3];
                cross(e0, e1, n);
                const float area = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                facing_up += n[0] * up_axis[0] + n[1] * up_axis[1] + n[2] * up_axis[2];
                total += area;
                height += area * (height_of(a) + height_of(b) + height_of(c)) / 3.0f; // from the camera, which is at 0
                const float m[3] = {(a[0] + b[0] + c[0]) / 3.0f, (a[1] + b[1] + c[1]) / 3.0f, (a[2] + b[2] + c[2]) / 3.0f};
                const float away = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
                if (away > 0.0f) to_camera -= (n[0] * m[0] + n[1] * m[1] + n[2] * m[2]) / away;
            }
            if (total <= 0.0f) return 0;
            // Just after a zone loads the camera may still be the last zone's, or moving into place: what it says then is taken
            // the same way, but anything it says later overrides it. (Facing the camera triangle by triangle until then, as
            // before, the walls changed their look all at once when it was over.)
            const bool settling = frame_ - piece_sides_since_ < kSidesSettle;
            if (std::fabs(facing_up) < 0.5f * total) {
                if (ordered) return zone_order_;
                // Upright (walls, faces of rock): the side most of it shows the camera, kept for the piece while the camera does not
                // clearly show it the other; one never seen clearly faces the camera triangle by triangle.
                int said = std::fabs(to_camera) >= 0.3f * total ? (to_camera > 0.0f ? 1 : -1) : 0;
                if (d.known_key != 0u) {
                    const auto [kept, added] = piece_sides_.try_emplace(d.known_key, static_cast<std::int8_t>(said));
                    if (!added) {
                        if (said != 0 && (settling || std::fabs(to_camera) >= 0.6f * total)) kept->second = static_cast<std::int8_t>(said);
                        else if (kept->second != 0) said = kept->second;
                        else kept->second = static_cast<std::int8_t>(said);
                    }
                }
                return said;
            }
            const int raw_up = facing_up > 0.0f ? 1 : -1;           // the order of the corners makes this side face up (1) or down
            // In a zone with an order: up where it says so; what it says faces down is an overhang when above the camera, and
            // ground the wrong way round when below it (not the angle it is seen from, which changes as the camera turns).
            // Once told, kept: the hunter climbing or dropping past it changes nothing.
            if (ordered) {
                const int said = raw_up * zone_order_ > 0 || height > 0.0f ? zone_order_ : -zone_order_;
                return d.known_key == 0u ? said : static_cast<int>(piece_sides_.try_emplace(d.known_key, static_cast<std::int8_t>(said)).first->second);
            }
            // The side facing down, as the camera sees it: clearly towards it means a roof seen from under it.
            const float down_to_camera = raw_up > 0 ? -to_camera : to_camera;
            const bool roof = height > 0.0f && down_to_camera >= 0.3f * total;
            const int wanted = roof ? -1 : 1;
            return raw_up == wanted ? 1 : -1;
        };
        // 1: the order of the corners gives the outside; -1: the other side; 0: towards the camera.
        const auto turn_out = [&](const float *a, float *n, int side) {
            const bool flip = side > 0 ? false : side < 0 ? true : n[0] * a[0] + n[1] * a[1] + n[2] * a[2] > 0.0f;
            if (flip) {
                for (int k = 0; k < 3; ++k) n[k] = -n[k];
            }
        };
        if (piece_sides_zone_ != zone_) {
            piece_sides_.clear();
            piece_sides_zone_ = zone_;
            piece_sides_since_ = frame_;
            zone_order_ = 0;
            zone_flat_by_piece_ = zone_order_final_ = false;
        }
        // One order of the corners all over the zone: the ground below the camera faces up with it, and neighbours run along
        // the edge they share in opposite directions. Then it says which side is out, wherever the camera is: judged from the
        // camera, the far sides of rocks and roofs were taken the wrong way round until it had walked around them, and their
        // shade came and went (in the village 27 to 221 of 3300 pieces changed sides each time it was worked out).
        static const bool judged = std::getenv("MHF_SHADOW_SIDES") != nullptr && std::getenv("MHF_SHADOW_SIDES")[0] == '0';
        // Told at once when a zone loads (guessed until it had settled, 300 to 900 pieces changed their shade together a moment after
        // the hunter came in); only a zone with no clear order waits for the camera to settle.
        const bool settled = frame_ - piece_sides_since_ >= kSidesSettle;
        if (!zone_order_final_ && !judged) {
            constexpr std::int8_t kEdgeTold = 2;
            edges_.clear();
            float up_area = 0.0f, down_area = 0.0f;
            std::size_t pieces = 0, triangles = 0, opposite = 0, along = 0, up_count = 0, down_count = 0;
            for (const Draw &d : draws_) {
                if (!is_solid(d)) continue;
                ++pieces;
                for (std::uint32_t v = d.first; v + 3u <= d.first + d.count; v += 3u, ++triangles) {
                    const float *a = vertices_.data() + static_cast<std::size_t>(v) * 5u, *b = a + 5, *c = a + 10;
                    const float e0[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e1[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                    float n[3];
                    cross(e0, e1, n);
                    const float area = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), rise = n[0] * up_axis[0] + n[1] * up_axis[1] + n[2] * up_axis[2];
                    if (height_of(a) < 0.0f && std::fabs(rise) >= 0.7f * area) {
                        (rise > 0.0f ? up_area : down_area) += area;
                        ++(rise > 0.0f ? up_count : down_count);
                    }
                    const std::uint32_t at[3] = {point_of(v), point_of(v + 1u), point_of(v + 2u)};
                    if (at[0] == at[1] || at[1] == at[2] || at[2] == at[0]) continue;
                    for (int k = 0; k < 3; ++k) {
                        const std::uint32_t p = at[k], q = at[(k + 1) % 3];
                        const std::int8_t way = p < q ? 1 : -1;
                        std::int8_t &seen = edges_[static_cast<std::uint64_t>(std::min(p, q)) << 32u | std::max(p, q)]; // never 0: p != q
                        if (seen == 0) seen = way;
                        else if (seen != kEdgeTold) (seen == way ? along : opposite)++, seen = kEdgeTold; // the first two at it
                    }
                }
            }
            if (pieces >= 200u && opposite + along >= 200u) {
                const bool fit = static_cast<double>(opposite) >= 0.9 * static_cast<double>(opposite + along);
                // A few huge, coarse parts (far hills, the underside of a cliff) can face down with a third of the area while the
                // ground that is walked on does not (the swamp's first zone): then most of the triangles tell. What lies flat in
                // such a zone is still judged piece by piece, as some of those parts are ground the wrong way round.
                // Which way the order goes is not asked of the camera: in every zone looked at (over 60) it is the game's own, ground
                // up, and a camera still under the map as the zone loads saw only undersides and turned a whole cave inside out.
                const std::size_t most_count = up_count;
                const bool by_area = up_area >= 0.9f * (up_area + down_area);
                const bool one = fit;
                const int before = zone_order_;
                if (one || settled) {
                    zone_flat_by_piece_ = one && !by_area;
                    zone_order_ = one ? 1 : 2;
                }
                zone_order_final_ = one || settled;
                if (zone_order_ != before)
                    std::fprintf(stderr, "[shadow] zone %d: %s (the ground faces up by %.1f %%, by triangles %.1f %%, %.1f %% of %zu shared edges fit, %zu pieces)\n", zone_,
                                 zone_flat_by_piece_ ? "the corners' order tells the outside of walls" : one ? "the corners' order tells the outside" : "no one order of the corners, sides judged from the camera",
                                 100.0 * static_cast<double>(up_area) / std::max(static_cast<double>(up_area + down_area), 1.0),
                                 100.0 * static_cast<double>(most_count) / std::max(static_cast<double>(up_count + down_count), 1.0),
                                 100.0 * static_cast<double>(opposite) / static_cast<double>(opposite + along), opposite + along, pieces);
            }
        }
        sides_built_settling_ = frame_ - piece_sides_since_ < kSidesSettle;
        draw_sides_.assign(draws_.size(), 0);
        for (std::size_t i = 0; i < draws_.size(); ++i) {
            if (solid_[i] != 0) draw_sides_[i] = static_cast<std::int8_t>((zone_order_ == 1 || zone_order_ == -1) && !zone_flat_by_piece_ ? zone_order_ : outside(draws_[i]));
        }
        static const bool sides_log = std::getenv("MHF_SHADOW_LOG") != nullptr;
        if (sides_log) {
            static std::unordered_map<std::uint64_t, int> before;
            int pieces = 0, changed_lying = 0, changed_upright = 0, ups[2] = {}, upright[2] = {}, side_up[2] = {};
            for (std::size_t i = 0; i < draws_.size(); ++i) {
                const Draw &d = draws_[i];
                if (!is_solid(d)) continue;
                ++pieces;
                float facing_up = 0.0f, total = 0.0f, to_camera = 0.0f;
                for (std::uint32_t v = d.first; v + 3u <= d.first + d.count; v += 3u) {
                    const float *a = vertices_.data() + static_cast<std::size_t>(v) * 5u, *b = a + 5, *c = a + 10;
                    const float e0[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e1[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                    float n[3];
                    cross(e0, e1, n);
                    total += std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    facing_up += n[0] * up_axis[0] + n[1] * up_axis[1] + n[2] * up_axis[2];
                    to_camera -= (n[0] * a[0] + n[1] * a[1] + n[2] * a[2]) / std::max(std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), 1.0f);
                }
                const bool lying = std::fabs(facing_up) >= 0.5f * total;
                if (lying) ups[facing_up > 0.0f]++, side_up[draw_sides_[i] > 0]++;
                else if (std::fabs(to_camera) >= 0.6f * total) upright[to_camera > 0.0f]++;
                if (d.known_key == 0u) continue;
                const auto [it, added] = before.try_emplace(d.known_key, draw_sides_[i]);
                if (!added && it->second != draw_sides_[i]) ++(lying ? changed_lying : changed_upright);
                it->second = draw_sides_[i];
            }
            std::fprintf(stderr, "[sides] %d pieces; changed: lying %d, upright %d; corners' order: lying up %d down %d (guessed outside +%d -%d), upright towards the camera %d away %d\n",
                         pieces, changed_lying, changed_upright, ups[1], ups[0], side_up[1], side_up[0], upright[1], upright[0]);
        }
        for (const Draw &d : draws_) {
            if (!is_solid(d)) continue;
            const int side = draw_sides_[static_cast<std::size_t>(&d - draws_.data())];
            for (std::uint32_t v = d.first; v + 3u <= d.first + d.count; v += 3u) {
                const float *a = vertices_.data() + static_cast<std::size_t>(v) * 5u, *b = a + 5, *c = a + 10;
                const float e0[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e1[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                float n[3];
                cross(e0, e1, n);
                if (seam(d, a) || (buried_wall(a) && may_be_buried(d))) { // neither must bend the ground around them
                    for (std::uint32_t k = 0; k < 3u; ++k) (void)point_of(v + k);
                    continue;
                }
                turn_out(a, n, side);
                for (std::uint32_t k = 0; k < 3u; ++k) {
                    const std::uint32_t at = point_of(v + k);
                    for (std::uint32_t j = 0; j < 3u; ++j) normals_[at + j] += n[j];
                }
            }
        }
        const auto reach = [&](std::uint32_t at) {
            float n[3] = {normals_[at], normals_[at + 1u], normals_[at + 2u]};
            if (!normalize(n)) return 1.0f;
            const float x = std::clamp((n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2] + 0.05f) / 0.25f, 0.0f, 1.0f);
            return x * x * (3.0f - 2.0f * x);
        };
        for (const Draw &d : draws_) {
            if (!is_solid(d)) continue;
            const int side = draw_sides_[static_cast<std::size_t>(&d - draws_.data())];
            for (std::uint32_t v = d.first; v + 3u <= d.first + d.count; v += 3u) {
                float r[3] = {reach(points[v]), reach(points[v + 1u]), reach(points[v + 2u])};
                // Thin upright strips between pieces of the ground are seams, not sides of anything.
                const float *t = vertices_.data() + static_cast<std::size_t>(v) * 5u;
                if (seam(d, t) || (buried_wall(t) && may_be_buried(d))) continue;
                // Normals are shared at the corners, which keeps low polygons from showing, but where a face of rock meets the ground its
                // corners lean up with the ground and its lower triangles would take the sun. What clearly turns away from it stays dark.
                // Only steep faces that stand tall: the ground's slopes and its small steps (the jungle's camp showed them as dark lines)
                // keep the light of their corners.
                const float rise = std::max({height_of(t), height_of(t + 5), height_of(t + 10)}) -
                                   std::min({height_of(t), height_of(t + 5), height_of(t + 10)});
                if (rise >= 250.0f) {
                    const float e0[3] = {t[5] - t[0], t[6] - t[1], t[7] - t[2]}, e1[3] = {t[10] - t[0], t[11] - t[1], t[12] - t[2]};
                    float n[3];
                    cross(e0, e1, n);
                    if (normalize(n) && std::fabs(n[0] * up_axis[0] + n[1] * up_axis[1] + n[2] * up_axis[2]) < 0.7f) {
                        turn_out(t, n, side);
                        const float x = std::clamp((n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2] + 0.25f) / 0.2f, 0.0f, 1.0f);
                        const float own = x * x * (3.0f - 2.0f * x);
                        for (float &f : r) f = std::min(f, own);
                    }
                }
                // Far away the coarse mountains would show their polygons: the shade fades out, and the game's own light stays.
                for (int k = 0; k < 3; ++k) {
                    const float *p = t + 5 * k;
                    const float dx = p[0] - center[0], dy = p[1] - center[1], dz = p[2] - center[2];
                    const float x = std::clamp((std::sqrt(dx * dx + dy * dy + dz * dz) - 14000.0f) / 6000.0f, 0.0f, 1.0f);
                    r[k] += (1.0f - r[k]) * x * x * (3.0f - 2.0f * x);
                }
                if (r[0] >= 1.0f && r[1] >= 1.0f && r[2] >= 1.0f) continue; // all in the sun
                for (std::uint32_t k = 0; k < 3u; ++k) {
                    const float *p = vertices_.data() + static_cast<std::size_t>(v + k) * 5u;
                    const float real = depths_[v + k], w = proj_[3] * p[2] + proj_[5];
                    const float worked_out = ((proj_[2] * p[2] + proj_[4]) / w * vz_[0] + vz_[1]) / 65535.0f;
                    // A cut-out's corners carry 2 more: shaded only where the picture's depth is the piece's own (not through its holes).
                    facing_.insert(facing_.end(), {p[0], p[1], p[2], r[k] + (d.cutout ? 2.0f : 0.0f), real >= 0.0f ? real - worked_out : 0.0f});
                }
            }
        }
    }
    if (!facing_reused) {
    facing_count_[next_map] = static_cast<int>(facing_.size() / 5u);
    for (const Draw &d : draws_) {
        if (d.count == 0 || d.target != address) continue;
        // What the list says is air, and whatever is taken for air or for a shell of the sky.
        // A veil that never gets near opaque, so what shows there is what lies behind it: the mouths of caves, foam on the sand.
        // That keeps its shade. The shapes in the sky do get near it, at the middle of their fades.
        // Not mist hanging far below the ground, as under the peak of zone 8 of the volcano: nothing lies behind it to keep any shade.
        bool far_below = zone_ >= 0 && zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/volcano/area8";
        for (std::uint32_t v = d.first; far_below && v < d.first + d.count; ++v) {
            far_below = height_of(vertices_.data() + static_cast<std::size_t>(v) * 5u) < feet - 1000.0f;
        }
        const bool veil = d.listed != 1 && d.alpha_high < 200.0f && !far_below;
        // What is taken for air counts high up, away from the ground it could lie over. The jungle's cave hangs its beams of light
        // right down to the floor, so there it counts at any height.
        bool taken_for_air = air(d) && !d.cutout;
        for (std::uint32_t v = d.first; taken_for_air && !air_reaches_ground && !far_below && v < d.first + d.count; ++v) {
            taken_for_air = height_of(vertices_.data() + static_cast<std::size_t>(v) * 5u) > feet + 600.0f;
        }
        // The tower's camp: its backdrop stands against the sky.
        const bool tower_backdrop = backdrop(groups_[d.group]) && zone_ >= 0 && zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/tower_1_2/base";
        const bool taken_for_sky = (shell(d) || tower_backdrop) && d.listed != 2;
        if (veil || (d.listed != 1 && !taken_for_air && !taken_for_sky)) continue;
        for (std::uint32_t v = d.first; v < d.first + d.count; ++v) {
            const float *q = vertices_.data() + static_cast<std::size_t>(v) * 5u;
            const float real = depths_[v], w = proj_[3] * q[2] + proj_[5];
            const float worked_out = ((proj_[2] * q[2] + proj_[4]) / w * vz_[0] + vz_[1]) / 65535.0f;
            facing_.insert(facing_.end(), {q[0], q[1], q[2], 1.0f, real >= 0.0f ? real - worked_out : 0.0f});
        }
    }
    clear_count_[next_map] = static_cast<int>(facing_.size() / 5u) - facing_count_[next_map];
    result.facing_new = true;
    result.facing = facing_;
    facing_held_ = next_map;
    facing_age_ = 0;
    // Worked out without the pieces left out of this flip (they were to come from the buffer kept, which another zone's or a
    // load made no good): worked out again whole on the next flip, not kept like this until it is due.
    if (left_known_ != 0u) facing_age_ = facing_flips();
    facing_reusable_ = whole_map && stage != nullptr;
    facing_zone_ = zone_;
    facing_eye_ = stage_eye;
    std::copy(dir, dir + 3, facing_dir_);
    }

    cur_ = (cur_ + 1) % kMaps;
    Pass &p = pass_;
    p.valid = true;
    p.generation = ++generation_;
    p.address = address;
    p.map = cur_;
    p.facing = facing_held_;
    std::copy(facing_motion, facing_motion + 12, p.facing_motion);
    std::copy(proj_, proj_ + 6, p.proj);
    std::copy(vz_, vz_ + 2, p.vz);
    std::copy(vp_, vp_ + 4, p.vp);
    std::copy(center, center + 3, p.center);
    std::copy(right, right + 3, p.right);
    std::copy(up, up + 3, p.up);
    std::copy(dir, dir + 3, p.dir);
    p.half = reach_;
    p.drop = whole_map ? 1e9f : drop_; // with the scenery in the map, nothing has to be cut off below a caster
    // The zone's darkness (0.4 where it has none), as the slider asks: at its middle as it is, lighter below it down to no shade,
    // darker above it up to half as dark again.
    const float slider = std::clamp(live_->shadow_strength.load(std::memory_order_relaxed), 0.0f, 1.0f);
    const float darker = slider <= 0.5f ? slider / 0.5f : 1.0f + (slider - 0.5f);
    p.darkness = std::clamp((zone_darkness >= 0.0f ? zone_darkness : 0.4f) * darker, 0.0f, 1.0f);
    // Zones 1, 2, 4, 5 and 6 of the swamp, 8 and 10 of the forest and hills, 1, 2, 3 and 7 of the old jungle, the old swamp's camp and zones 1, 2, 4 and 9, the town's zone 3 the fortress's zones 2 to 5 and the peak's zone 1 hang in mist: far shadows fade with the game's fog.
    const std::string &fog_zone = zone_ >= 0 ? zone_names_[static_cast<std::size_t>(zone_)] : std::string();
    const bool fog_fades = fog_zone == "areas/hunting/swamp/area1" || fog_zone == "areas/hunting/swamp/area2" || fog_zone == "areas/hunting/swamp/area4" ||
                           fog_zone == "areas/hunting/swamp/area5" || fog_zone == "areas/hunting/swamp/area6" ||
                           fog_zone == "areas/hunting/forestandhills/area8" || fog_zone == "areas/hunting/forestandhills/area10" ||
                           fog_zone == "areas/hunting/old_jungle/area1" || fog_zone == "areas/hunting/old_jungle/area2" ||
                           fog_zone == "areas/hunting/old_jungle/area3" || fog_zone == "areas/hunting/old_jungle/area7" ||
                           fog_zone == "areas/hunting/old_swamp/base" || fog_zone == "areas/hunting/old_swamp/area1" ||
                           fog_zone == "areas/hunting/old_swamp/area2" || fog_zone == "areas/hunting/old_swamp/area4" ||
                           fog_zone == "areas/hunting/old_swamp/area9" || fog_zone == "areas/hunting/town/area3" ||
                           fog_zone == "areas/hunting/fortress/area5" || fog_zone == "areas/hunting/fortress/area2" ||
                           fog_zone == "areas/hunting/fortress/area3" || fog_zone == "areas/hunting/fortress/area4" ||
                           fog_zone == "areas/hunting/snowy_mountains_peak/area1";
    p.fog[0] = fog_[0];
    p.fog[1] = fog_[1];
    // How hard: the swamp's twice as hard as the game's fog. The old swamp's mist is lighter, a fifth of that.
    const bool light_mist = fog_zone.rfind("areas/hunting/old_swamp/", 0) == 0;
    // The forest's zones 8 and 10, 0.6.
    const bool forest_mist = fog_zone == "areas/hunting/forestandhills/area8" || fog_zone == "areas/hunting/forestandhills/area10";
    // The old jungle's and the fortress's zone 5, half.
    const bool half_mist = fog_zone.rfind("areas/hunting/old_jungle/", 0) == 0 || fog_zone == "areas/hunting/fortress/area5"; // and the fortress's
    const bool town_mist = fog_zone == "areas/hunting/town/area3"; // the town's, 0.7
    // The peak's fog lies far: its fade is 4.2 times the swamp's, for it to show.
    const bool peak_mist = fog_zone == "areas/hunting/snowy_mountains_peak/area1";
    p.fog[2] = fog_fades && fog_frame_ == frame_ ? 2.0f * (light_mist ? 0.2f : forest_mist ? 0.6f : half_mist ? 0.5f : town_mist ? 0.7f : peak_mist ? 4.2f : 1.0f) : 0.0f;
    // The player and what it carries, on a small map of its own.
    player_groups_.clear();
    p.player_half = 0.0f;
    if (own_map) {
        p.player_half = 800.0f;
        float c[3];
        centre_of(*hunter, c);
        const float player_texel = 2.0f * p.player_half / static_cast<float>(kPlayerMapSize);
        float across[2] = {}, world_across[2] = {}, along = 0.0f;
        for (int k = 0; k < 3; ++k) {
            across[0] += c[k] * right[k];
            across[1] += c[k] * up[k];
            along += c[k] * dir[k];
            world_across[0] += world_origin[k] * right[k];
            world_across[1] += world_origin[k] * up[k];
        }
        for (int i = 0; i < 2; ++i) across[i] = std::floor((across[i] - world_across[i]) / player_texel) * player_texel + world_across[i];
        for (int k = 0; k < 3; ++k) p.player_center[k] = right[k] * across[0] + up[k] * across[1] + dir[k] * along;
        for (std::uint32_t i = 0; i < groups_.size(); ++i) {
            const Group &g = groups_[i];
            if (g.triangles == 0) continue;
            float o[3];
            centre_of(g, o);
            const float dx = o[0] - c[0], dy = o[1] - c[1], dz = o[2] - c[2];
            if (&g == hunter || (!g.skinned && g.size() <= 400.0f && dx * dx + dy * dy + dz * dz < 350.0f * 350.0f)) player_groups_.push_back(i);
        }
    }
    place_figures(own_map ? hunter : nullptr, world_origin, p);
    // What was mapped stays, for the in-between pictures to map it again with the characters where they are by then.
    Kept &kept = kept_[p.generation % 3u];
    kept.generation = p.generation;
    kept.ranges.clear();
    for (const Range &r : ranges_) {
        const Draw &d = draws_[r.draw];
        KeptRange k;
        k.first = r.first;
        k.count = r.count;
        k.vertices = d.vertices;
        k.texture = d.texture != 0 && d.func != 1 ? d.texture : 0;
        std::copy(d.xform, d.xform + 4, k.xform);
        k.func = d.texture != 0 ? d.func : 1;
        k.ref = d.ref;
        k.mask = d.mask;
        k.clamp_s = d.clamp_s;
        k.clamp_t = d.clamp_t;
        // Trunks and posts are scenery to the game, but as thin as the soft edge of the scenery's shadows: theirs would vanish.
        k.scenery = !(d.cutout || casts(groups_[d.group]) || d.height() >= 1.5f * d.width());
        k.player = std::find(player_groups_.begin(), player_groups_.end(), d.group) != player_groups_.end();
        k.own = own_map && &groups_[d.group] == hunter;
        if (k.player) {
            k.field = 0;
        } else if (const std::int32_t at = figure_of_[d.group]; at >= 0) {
            const Figure &f = figures_[static_cast<std::size_t>(at)];
            k.field = static_cast<std::int8_t>(f.field);
            k.player = f.field >= 0 && !f.both;
            if (groups_[d.group].skinned) k.figure = f.id;
        }
        // Not the cut-outs: their shape comes from a texture, and the one remembered may be gone by the time the map is drawn again.
        k.fixed = whole_map && !groups_[d.group].skinned && !casts(groups_[d.group]) && !d.cutout;
        kept.ranges.push_back(k);
    }
    shadow::pack_vertices(vertices_, kept.ranges, kept.vertices);
    // The scenery does not move, so its shadows need not be drawn again: what has been seen of it is kept (and goes on casting
    // when the camera turns away), its map is copied, and only what moves is drawn over that.
    bool scenery_kept = false;
    // Zone 6 of the desert loses all its shadows with this, coming from zone 7, for a reason not found yet; zone 9 of the jungle
    // gets them wrong coming from zone 7 the same way.
    // Zone 2 of the snowy mountains has two floors, and what was kept from one is wrong on the other.
    const bool nothing_kept_here = zone_ >= 0 && (zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/desert/area6" ||
                                                         zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/jungle/area9" ||
                                                         zone_names_[static_cast<std::size_t>(zone_)] == "areas/hunting/snowy_mountains/area2");
    if (nothing_kept_here && known_zone_ != zone_) {
        forget_scenery();
        known_zone_ = zone_;
    }
    if (whole_map && stage != nullptr && !nothing_kept_here) {
        // What was kept belongs to the zone it was seen in, and its sun: nothing of it carries over to another.
        if (known_zone_ != zone_) forget_scenery();
        // The frame: the biggest group holding a piece that gave it before. None: another area, and everything starts again.
        const Group *anchor = nullptr;
        for (const Draw &d : draws_) {
            const Group &g = groups_[d.group];
            if (d.count == 0 || g.skinned || seen_anchor_.count(d.vertices) == 0) continue;
            if (anchor == nullptr || g.triangles > anchor->triangles) anchor = &g;
        }
        if (anchor == nullptr) {
            forget_scenery();
            anchor = stage;
        }
        for (const Draw &d : draws_) {
            if (&groups_[d.group] == anchor) seen_anchor_.insert(d.vertices);
        }
        const interpolation::Matrix to_eye = interpolation::multiply(four_by_four(anchor->view), four_by_four(anchor->world));
        interpolation::Matrix to_seen{};
        if (interpolation::affine_inverse(to_eye, to_seen)) {
            const auto point = [](const interpolation::Matrix &m, const float *x, float *out) {
                for (std::size_t k = 0; k < 3; ++k) out[k] = m[k] * x[0] + m[4 + k] * x[1] + m[8 + k] * x[2] + m[12 + k];
            };
            const auto way = [&](const interpolation::Matrix &m, const float *x, float *out) {
                for (std::size_t k = 0; k < 3; ++k) out[k] = m[k] * x[0] + m[4 + k] * x[1] + m[8 + k] * x[2];
                normalize(out);
            };
            // A piece is known by its vertices, its texture and where it stands. Most of what is on the screen should be known by
            // now; if not, the frame is not the one it was, and nothing is learnt from this picture.
            std::vector<std::size_t> fresh;
            std::size_t seen = left_known_, known = left_known_;
            std::vector<std::uint64_t> fresh_keys;
            for (std::size_t i = 0; i < kept.ranges.size(); ++i) {
                const KeptRange &r = kept.ranges[i];
                if (!r.fixed) continue;
                ++seen;
                float at[3];
                point(to_seen, kept.vertices.data() + static_cast<std::size_t>(r.first) * 5u, at);
                std::uint64_t key = 1469598103934665603ull;
                const auto mix = [&key](std::uint64_t v) { key = (key ^ v) * 1099511628211ull; };
                mix(r.vertices);
                mix(r.count);
                mix(draws_[ranges_[i].draw].texture_hash);
                for (const float c : at) mix(static_cast<std::uint64_t>(static_cast<std::int64_t>(std::floor(c / 32.0f))));
                if (seen_keys_.count(key) != 0) {
                    ++known;
                } else {
                    fresh.push_back(i);
                    fresh_keys.push_back(key);
                }
            }
            const bool trusted = seen_keys_.size() < 64u || known * 4u >= seen;
            // What needs no looking at from now on: the scenery that is kept, and that which casts nothing.
            if (known_zone_ != zone_ || !trusted) {
                known_.clear();
                left_now_.clear();
            }
            known_zone_ = zone_;
            if (trusted) {
                const std::size_t known_before = known_.size();
                std::unordered_set<std::uint32_t> not_kept_yet;
                for (const std::size_t i : fresh) not_kept_yet.insert(ranges_[i].draw);
                for (std::uint32_t i = 0; i < draws_.size(); ++i) {
                    const Draw &d = draws_[i];
                    const Group &g = groups_[d.group];
                    if (d.known_key == 0u || d.count == 0 || g.skinned || casts(g) || d.cutout || d.target != address || air(d) || shell(d) || backdrop(g) || not_kept_yet.count(i) != 0) continue;
                    KnownPiece known_piece;
                    std::copy(d.low, d.low + 3, known_piece.low);
                    std::copy(d.high, d.high + 3, known_piece.high);
                    known_piece.triangles = d.count / 3u;
                    known_[d.known_key] = known_piece;
                }
                if (known_.size() != known_before) left_now_.clear(); // it says of some that they are not known
            }
            seen_doubts_ = trusted ? 0 : seen_doubts_ + 1;
            if (seen_doubts_ >= 30) forget_scenery();
            if (trusted && seen_vertices_.size() < 6000000u) {
                for (std::size_t n = 0; n < fresh.size(); ++n) {
                    KeptRange r = kept.ranges[fresh[n]];
                    const std::uint32_t first = static_cast<std::uint32_t>(seen_vertices_.size() / 5u);
                    seen_vertices_.resize(seen_vertices_.size() + static_cast<std::size_t>(r.count) * 5u);
                    float *out = seen_vertices_.data() + static_cast<std::size_t>(first) * 5u;
                    const float *in = kept.vertices.data() + static_cast<std::size_t>(r.first) * 5u;
                    for (std::uint32_t v = 0; v < r.count; ++v, in += 5, out += 5) {
                        point(to_seen, in, out);
                        out[3] = in[3];
                        out[4] = in[4];
                    }
                    r.first = first;
                    // Solid as it is kept: plain surfaces too have a low alpha test on, and by the time the map is drawn again their
                    // texture may be gone, or be another one by then, and the test would throw away the rock.
                    r.texture = 0;
                    r.func = 1;
                    seen_ranges_.push_back(r);
                    seen_keys_.insert(fresh_keys[n]);
                    seen_grew_ = true;
                }
            }
            if (trusted && !seen_ranges_.empty()) {
                float seen_dir[3] = {};
                if (seen_built_) way(to_eye, seen_dir_, seen_dir);
                float now[3] = {};
                if (seen_built_) point(to_seen, center, now);
                const float dx = now[0] - seen_center_[0], dy = now[1] - seen_center_[1], dz = now[2] - seen_center_[2];
                const bool moved = dx * dx + dy * dy + dz * dz > 0.09f * reach_ * reach_;
                const bool turned = seen_dir[0] * dir[0] + seen_dir[1] * dir[1] + seen_dir[2] * dir[2] < 0.9999f;
                ++seen_age_;
                if (!seen_built_ || moved || turned || (seen_grew_ && seen_age_ >= 20)) {
                    point(to_seen, center, seen_center_);
                    way(to_seen, right, seen_right_);
                    way(to_seen, up, seen_up_);
                    way(to_seen, dir, seen_dir_);
                    seen_eye_vertices_ = seen_vertices_;
                    for (std::size_t v = 0; v + 5u <= seen_eye_vertices_.size(); v += 5u) {
                        float *x = seen_eye_vertices_.data() + v;
                        const float world[3] = {x[0], x[1], x[2]};
                        point(to_eye, world, x);
                    }
                    result.scenery_redraw = true;
                    result.scenery_pass = p;
                    result.scenery = MapGeometry{seen_eye_vertices_, seen_ranges_};
                    seen_built_ = true;
                    seen_grew_ = false;
                    seen_age_ = 0;
                }
                // The map hangs where it was drawn, seen from this picture.
                point(to_eye, seen_center_, p.center);
                way(to_eye, seen_right_, p.right);
                way(to_eye, seen_up_, p.up);
                way(to_eye, seen_dir_, p.dir);
                scenery_kept = true;
            }
        }
    }
    result.scenery_kept = scenery_kept;
    // Debugging: MHF_SHADOW_LOG=1 prints what each flip's shadows were made of, when it is not what the last one's were.
    static const bool log = std::getenv("MHF_SHADOW_LOG") != nullptr;
    if (log) {
        static int last[8] = {};
        static std::uint64_t flips = 0;
        ++flips;
        std::size_t seen_tris = 0, drawn = 0, gathered = vertices_.size() / 15u, cutouts = 0;
        for (const KeptRange &r : seen_ranges_) seen_tris += r.count / 3u;
        for (const Range &r : ranges_) drawn += r.count / 3u, cutouts += draws_[r.draw].cutout ? r.count / 3u : 0u;
        const int now[8] = {zone_, facing_count_[facing_held_], clear_count_[facing_held_], result.facing_new ? 1 : 0, scenery_kept ? 1 : 0,
                            result.scenery_redraw ? 1 : 0, hunter != nullptr ? static_cast<int>(hunter->triangles) : 0, stage != nullptr ? 1 : 0};
        if (!std::equal(now, now + 8, last) || flips % 60u == 0u) {
            std::fprintf(stderr, "[shadow] flip %llu zone %d (%s) facing %d clear %d%s kept %d%s seen %zu gathered %zu in %zu drawn %zu cutouts %zu left %u hunter %d dir %.3f %.3f %.3f dark %.2f\n",
                         static_cast<unsigned long long>(flips), zone_, zone_ >= 0 ? zone_names_[static_cast<std::size_t>(zone_)].c_str() : "-", now[1], now[2],
                         now[3] != 0 ? " NEW" : "", now[4], now[5] != 0 ? " REDRAWN" : "", seen_tris, gathered, draws_.size(), drawn, cutouts, left_known_, now[6],
                         static_cast<double>(seen_dir_[0]), static_cast<double>(seen_dir_[1]), static_cast<double>(seen_dir_[2]), static_cast<double>(p.darkness));
        }
        std::copy(now, now + 8, last);
    }
    return true;
}

void Planner::pair_player_pieces(const Kept &kept, const Kept &older, const interpolation::Matrix &motion, float reach) {
    // Pieces of one model are drawn many times (Freedom's scenery and villagers, which all fall on the player's map there), and
    // they come and go from what is drawn: the first piece of the model in drawing order is often another one, whose shadow
    // then slid across the ground between the two places at every in-between picture. And looking each one up from the start
    // cost as much as the pieces squared.
    pairs_generation_ = kept.generation;
    pairs_.assign(kept.ranges.size(), -1);
    const auto key = [](const KeptRange &r) { return static_cast<std::uint64_t>(r.vertices) << 32u | r.count; };
    const auto centre = [](const std::vector<float> &v, const KeptRange &r, float *out) {
        out[0] = out[1] = out[2] = 0.0f;
        const float *x = v.data() + static_cast<std::size_t>(r.first) * 5u;
        for (std::uint32_t i = 0; i < r.count; ++i, x += 5) {
            out[0] += x[0];
            out[1] += x[1];
            out[2] += x[2];
        }
        for (int k = 0; k < 3; ++k) out[k] /= static_cast<float>(std::max<std::uint32_t>(r.count, 1u));
    };
    pair_index_.clear();
    pair_index_.reserve(older.ranges.size());
    for (std::uint32_t i = 0; i < older.ranges.size(); ++i) {
        if (older.ranges[i].count != 0) pair_index_.emplace_back(key(older.ranges[i]), i);
    }
    std::sort(pair_index_.begin(), pair_index_.end());
    pair_centres_.resize(older.ranges.size());
    pair_state_.assign(older.ranges.size(), 0);
    // The hunter's own by their order (shadow_pairs.hpp); the rest, and what that leaves, by the nearest of its kind.
    const auto own = [&key](const Kept &k, std::vector<std::uint32_t> &at) {
        std::vector<std::uint64_t> keys;
        for (std::uint32_t i = 0; i < k.ranges.size(); ++i) {
            if (!k.ranges[i].own || k.ranges[i].count == 0) continue;
            at.push_back(i);
            keys.push_back(key(k.ranges[i]));
        }
        return keys;
    };
    std::vector<std::uint32_t> own_now, own_before;
    const std::vector<std::uint64_t> keys_now = own(kept, own_now), keys_before = own(older, own_before);
    const std::vector<std::int32_t> in_order = pair_in_order(keys_now, keys_before);
    for (std::size_t i = 0; i < in_order.size(); ++i) {
        if (in_order[i] < 0) continue;
        const std::uint32_t o = own_before[static_cast<std::size_t>(in_order[i])];
        pairs_[own_now[i]] = static_cast<std::int32_t>(o);
        pair_state_[o] = 2;
    }
    pair_figures(kept, older, motion);
    for (std::size_t i = 0; i < kept.ranges.size(); ++i) {
        const KeptRange &r = kept.ranges[i];
        if (r.field < 0 || r.count == 0 || pairs_[i] != -1) continue;
        const std::uint64_t wanted = key(r);
        const auto lo = std::lower_bound(pair_index_.begin(), pair_index_.end(), std::pair{wanted, std::uint32_t{0}});
        if (lo == pair_index_.end() || lo->first != wanted) continue;
        float here[3];
        centre(kept.vertices, r, here);
        std::int32_t best = -1;
        float best_d2 = reach * reach;
        for (auto it = lo; it != pair_index_.end() && it->first == wanted; ++it) {
            const std::uint32_t o = it->second;
            if (pair_state_[o] == 0) {
                float c[3];
                centre(older.vertices, older.ranges[o], c);
                for (std::size_t k = 0; k < 3; ++k) pair_centres_[o][k] = motion[k] * c[0] + motion[4 + k] * c[1] + motion[8 + k] * c[2] + motion[12 + k];
                pair_state_[o] = 1;
            }
            if (pair_state_[o] == 2) continue;
            const float dx = pair_centres_[o][0] - here[0], dy = pair_centres_[o][1] - here[1], dz = pair_centres_[o][2] - here[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 < best_d2) {
                best_d2 = d2;
                best = static_cast<std::int32_t>(o);
            }
        }
        if (best < 0) continue;
        pair_state_[static_cast<std::size_t>(best)] = 2;
        pairs_[i] = best;
    }
    // Debugging (MHF_SHADOW_PAIRS=1): every 60th flip, the player's pieces, those without a partner, and how far the rest go.
    static const bool told = std::getenv("MHF_SHADOW_PAIRS") != nullptr;
    if (!told || kept.generation % 60u >= 2u) return;
    std::size_t pieces = 0, alone = 0;
    std::string lines;
    for (std::size_t i = 0; i < kept.ranges.size(); ++i) {
        const KeptRange &r = kept.ranges[i];
        if (!r.player || r.count == 0) continue;
        ++pieces;
        float here[3], far = 0.0f, mean = 0.0f;
        centre(kept.vertices, r, here);
        if (pairs_[i] >= 0) {
            const KeptRange &from = older.ranges[static_cast<std::size_t>(pairs_[i])];
            for (std::uint32_t v = 0; v < r.count; ++v) {
                const float *n = kept.vertices.data() + (static_cast<std::size_t>(r.first) + v) * 5u, *o = older.vertices.data() + (static_cast<std::size_t>(from.first) + v) * 5u;
                float d2 = 0.0f;
                for (std::size_t k = 0; k < 3; ++k) {
                    const float d = motion[k] * o[0] + motion[4 + k] * o[1] + motion[8 + k] * o[2] + motion[12 + k] - n[k];
                    d2 += d * d;
                }
                far = std::max(far, std::sqrt(d2));
                mean += std::sqrt(d2) / static_cast<float>(r.count);
            }
        } else {
            ++alone;
        }
        char line[120];
        std::snprintf(line, sizeof line, " %08x/%u%s%.0f..%.0f", r.vertices, r.count, pairs_[i] < 0 ? " ALONE " : ":", static_cast<double>(mean), static_cast<double>(far));
        if (pieces <= 24u) lines += line;
    }
    std::fprintf(stderr, "[pairs] flip %llu: %zu pieces, %zu alone |%s\n", static_cast<unsigned long long>(kept.generation), pieces, alone, lines.c_str());
}

void Planner::pair_figures(const Kept &kept, const Kept &older, const interpolation::Matrix &motion) {
    // As the hunter, a character is many small pieces that look alike, and only their order tells them apart.
    struct Pieces {
        std::uint32_t figure{};
        std::vector<std::uint32_t> now, before;
        std::vector<std::uint64_t> keys_now, keys_before;
    };
    std::array<Pieces, kFields> all;
    const auto key = [](const KeptRange &r) { return static_cast<std::uint64_t>(r.vertices) << 32u | r.count; };
    bool any = false;
    for (std::uint32_t i = 0; i < kept.ranges.size(); ++i) {
        const KeptRange &r = kept.ranges[i];
        if (r.field <= 0 || r.figure == 0 || r.count == 0) continue;
        Pieces &f = all[static_cast<std::size_t>(r.field)];
        f.figure = r.figure;
        f.now.push_back(i);
        f.keys_now.push_back(key(r));
        pairs_[i] = -2;
        any = true;
    }
    if (!any) return;
    for (std::uint32_t i = 0; i < older.ranges.size(); ++i) {
        const KeptRange &r = older.ranges[i];
        if (r.figure == 0 || r.count == 0) continue;
        for (Pieces &f : all) {
            if (f.figure != r.figure) continue;
            f.before.push_back(i);
            f.keys_before.push_back(key(r));
        }
    }
    for (std::size_t field = 1; field < all.size(); ++field) {
        const Pieces &f = all[field];
        const std::vector<std::int32_t> in_order = pair_in_order(f.keys_now, f.keys_before);
        // Two of one model can be taken for each other while the camera turns: a shadow must not fly from one to the other. By the
        // first corner of each pair.
        float moved[3] = {}, pairs = 0.0f;
        for (std::size_t i = 0; i < in_order.size(); ++i) {
            if (in_order[i] < 0) continue;
            const float *n = kept.vertices.data() + static_cast<std::size_t>(kept.ranges[f.now[i]].first) * 5u;
            const float *o = older.vertices.data() + static_cast<std::size_t>(older.ranges[f.before[static_cast<std::size_t>(in_order[i])]].first) * 5u;
            for (std::size_t k = 0; k < 3; ++k) moved[k] += motion[k] * o[0] + motion[4 + k] * o[1] + motion[8 + k] * o[2] + motion[12 + k] - n[k];
            pairs += 1.0f;
        }
        const float most = 200.0f * std::max(pairs, 1.0f);
        if (moved[0] * moved[0] + moved[1] * moved[1] + moved[2] * moved[2] > most * most) continue;
        for (std::size_t i = 0; i < in_order.size(); ++i) {
            if (in_order[i] < 0) continue;
            const std::uint32_t o = f.before[static_cast<std::size_t>(in_order[i])];
            pairs_[f.now[i]] = static_cast<std::int32_t>(o);
            pair_state_[o] = 2;
        }
    }
}

void Planner::place_figures(const Group *hunter, const float *world_origin, Pass &p) {
    for (Pass::Field &field : p.fields) field = {};
    figures_.clear();
    figure_boxes_.clear();
    figure_of_.assign(groups_.size(), -1);
    if (small_fields_ < 0) return;
    // A character is a skinned object; what it is made of besides (another skinned one within it) goes with it.
    const auto within = [](const FigureBox &box, const Group &g, float room) {
        for (int k = 0; k < 3; ++k) {
            const float c = 0.5f * (g.eye_low[k] + g.eye_high[k]);
            if (c < box.low[k] - room || c > box.high[k] + room) return false;
        }
        return true;
    };
    constexpr std::size_t kMost = 48;
    const auto is_player = [&](std::uint32_t i) { return std::find(player_groups_.begin(), player_groups_.end(), i) != player_groups_.end(); };
    for (std::uint32_t i = 0; i < groups_.size() && figure_boxes_.size() < kMost; ++i) {
        const Group &g = groups_[i];
        if (g.triangles == 0 || !g.skinned) continue;
        const bool player = &g == hunter;
        const auto box = std::find_if(figure_boxes_.begin(), figure_boxes_.end(), [&](const FigureBox &b) {
            return !player && &groups_[b.group] != hunter && within(b, g, 0.0f) && g.size() <= groups_[b.group].size();
        });
        if (box != figure_boxes_.end()) {
            figure_of_[i] = static_cast<std::int32_t>(box - figure_boxes_.begin());
            for (int k = 0; k < 3; ++k) {
                box->low[k] = std::min(box->low[k], g.eye_low[k]);
                box->high[k] = std::max(box->high[k], g.eye_high[k]);
            }
            continue;
        }
        figure_of_[i] = static_cast<std::int32_t>(figure_boxes_.size());
        FigureBox &b = figure_boxes_.emplace_back();
        b.group = i;
        std::copy_n(g.eye_low, 3, b.low);
        std::copy_n(g.eye_high, 3, b.high);
        Figure &f = figures_.emplace_back();
        f.size = g.size();
        f.player = player;
    }
    // And what it carries: small things that are not skinned.
    for (std::uint32_t i = 0; i < groups_.size(); ++i) {
        const Group &g = groups_[i];
        if (g.triangles == 0 || g.skinned || g.size() > 400.0f || is_player(i)) continue;
        for (std::size_t b = 0; b < figure_boxes_.size(); ++b) {
            FigureBox &box = figure_boxes_[b];
            if (figures_[b].player || g.size() > 1.5f * figures_[b].size || !within(box, g, 0.0f)) continue;
            figure_of_[i] = static_cast<std::int32_t>(b);
            for (int k = 0; k < 3; ++k) {
                box.low[k] = std::min(box.low[k], g.eye_low[k]);
                box.high[k] = std::max(box.high[k], g.eye_high[k]);
            }
            break;
        }
    }
    // Its model: the texture most of it has (an eye blinks with another).
    for (const Draw &d : draws_) {
        if (d.count == 0 || !groups_[d.group].skinned || figure_of_[d.group] < 0) continue;
        auto &textures = figure_boxes_[static_cast<std::size_t>(figure_of_[d.group])].textures;
        const auto at = std::find_if(textures.begin(), textures.end(), [&](const auto &t) { return t.first == d.texture_hash; });
        if (at != textures.end()) at->second += d.count;
        else textures.emplace_back(d.texture_hash, d.count);
    }
    const auto dot = [](const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    for (std::size_t i = 0; i < figures_.size(); ++i) {
        Figure &f = figures_[i];
        const FigureBox &b = figure_boxes_[i];
        std::uint32_t most = 0;
        for (const auto &[hash, count] : b.textures) {
            if (count > most || (count == most && hash < f.key)) most = count, f.key = hash;
        }
        float reach[2] = {};
        for (int k = 0; k < 3; ++k) {
            f.centre[k] = 0.5f * (b.low[k] + b.high[k]);
            const float side = 0.5f * (b.high[k] - b.low[k]);
            reach[0] += std::fabs(p.right[k]) * side;
            reach[1] += std::fabs(p.up[k]) * side;
        }
        f.radius = std::max(reach[0], reach[1]);
    }
    figure_fields_.update(figures_, small_fields_, large_fields_);
    for (const Figure &f : figures_) {
        if (f.field <= 0) continue;
        // On whole texels that hang from the world, as the player's map.
        Pass::Field &field = p.fields[f.field];
        const float texel = 2.0f * f.half / static_cast<float>(field_rect(f.field).size);
        const float x0 = dot(world_origin, p.right), y0 = dot(world_origin, p.up);
        const float x = std::floor((dot(f.centre, p.right) - x0) / texel) * texel + x0, y = std::floor((dot(f.centre, p.up) - y0) / texel) * texel + y0;
        const float along = dot(f.centre, p.dir);
        for (int k = 0; k < 3; ++k) field.center[k] = p.right[k] * x + p.up[k] * y + p.dir[k] * along;
        field.half = f.half;
        field.tight = std::min(f.radius + 0.125f * f.half, 0.97f * f.half);
        field.soft = f.soft;
    }
    // Debugging (MHF_SHADOW_FIGURES_LOG=1): every 60th flip, the characters, their fields and the units of the world a texel takes.
    static const bool told = std::getenv("MHF_SHADOW_FIGURES_LOG") != nullptr;
    if (!told) return;
    // And each time the biggest one's shadow (a monster's) goes to another map: more than two within half a second flicker.
    const Figure *big = nullptr;
    for (const Figure &f : figures_) {
        if (f.size > 1200.0f && (big == nullptr || f.size > big->size)) big = &f;
    }
    const ShadowChanges::Where was = shadow_changes_.where();
    int soon = 0;
    if (shadow_changes_.flip(p.generation, big == nullptr ? ShadowChanges::kNone : big->player ? ShadowChanges::kHunters : big->field > 0 ? ShadowChanges::kField : ShadowChanges::kBig, soon)) {
        static constexpr const char *kPlaces[] = {"none", "the hunter's map", "its field", "the big map"};
        std::fprintf(stderr, "[figures] flip %llu: the monster's shadow from %s to %s, %d changes in 0.5 s\n", static_cast<unsigned long long>(p.generation),
                     kPlaces[was], kPlaces[shadow_changes_.where()], soon);
    }
    if (p.generation % 60u != 0u) return;
    std::string line;
    char part[120];
    for (const Figure &f : figures_) {
        const float texel = f.player ? 2.0f * p.player_half / 1024.0f : f.field > 0 ? 2.0f * f.half / static_cast<float>(field_rect(f.field).size) : 2.0f * reach_ / static_cast<float>(size_);
        std::snprintf(part, sizeof part, " %u:%s%d size %.0f away %.0f texel %.2f soft %.1f |", f.id, f.player ? "player" : "field", f.field, static_cast<double>(f.size),
                      static_cast<double>(std::sqrt(dot(f.centre, f.centre))), static_cast<double>(texel), static_cast<double>(f.soft));
        line += part;
    }
    std::fprintf(stderr, "[figures] flip %llu:%s\n", static_cast<unsigned long long>(p.generation), line.c_str());
}

// ---------------------------------------------------------------- in-between pictures

bool Planner::player_between(const Pass &flip, const interpolation::Matrix &motion, float t, MapGeometry &out) {
    // Only the pieces with a small map: the maps drawn here hold nothing else, so nothing else is copied or uploaded (the scenery's
    // vertices are most of the picture, and copying them for every in-between picture cost more than drawing the map).
    const Kept &kept = kept_[flip.generation % 3u];
    const Kept &older = kept_[(flip.generation + 2u) % 3u];
    if (kept.generation != flip.generation) return false;
    between_.clear();
    between_ranges_.clear();
    const bool blend = older.generation + 1u == kept.generation;
    // Each piece's partner in the flip before, worked out once for all the in-between pictures of this flip.
    if (blend && pairs_generation_ != kept.generation) pair_player_pieces(kept, older, motion, 0.25f * flip.player_half);
    // In the order of the buffer, where those of one state are together (draw_calls makes one call of them).
    between_order_.clear();
    for (std::size_t i = 0; i < kept.ranges.size(); ++i) {
        if (kept.ranges[i].field >= 0) between_order_.push_back(i);
    }
    std::sort(between_order_.begin(), between_order_.end(),
              [&](std::size_t a, std::size_t b) { return kept.ranges[a].first < kept.ranges[b].first; });
    for (const std::size_t i : between_order_) {
        const KeptRange &r = kept.ranges[i];
        KeptRange piece = r;
        piece.first = static_cast<std::uint32_t>(between_.size() / 5u);
        const float *source = kept.vertices.data() + static_cast<std::size_t>(r.first) * 5u;
        between_.insert(between_.end(), source, source + static_cast<std::size_t>(r.count) * 5u);
        between_ranges_.push_back(piece);
        if (!blend || pairs_[i] < 0) continue;
        const KeptRange &from = older.ranges[static_cast<std::size_t>(pairs_[i])];
        for (std::uint32_t v = 0; v < r.count; ++v) {
            float *o = between_.data() + (static_cast<std::size_t>(piece.first) + v) * 5u;
            const float *in = older.vertices.data() + (static_cast<std::size_t>(from.first) + v) * 5u;
            for (int k = 0; k < 3; ++k) {
                const float old_here = motion[static_cast<std::size_t>(k)] * in[0] + motion[static_cast<std::size_t>(4 + k)] * in[1] +
                                       motion[static_cast<std::size_t>(8 + k)] * in[2] + motion[static_cast<std::size_t>(12 + k)];
                o[k] = old_here + (o[k] - old_here) * t;
            }
        }
    }
    out = MapGeometry{between_, between_ranges_};
    return true;
}

} // namespace mhf::psp::shadow
