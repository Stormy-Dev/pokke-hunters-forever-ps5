#pragma once

// Projected shadows (enhancement, docs/05-runtime-hle.md §6): what of a picture casts, where the sun is, which surfaces
// turn away from it and what is kept from one picture to the next, worked out on the CPU without drawing anything. Both
// GPU renderers (gl_backend.cpp, vk_backend.cpp) feed it the GE's draws as they come and draw what it decides: the maps
// of shadows, the side shade, the shade multiplied into the picture, and the mask of see-through effects. The rules were
// made with the OpenGL renderer, zone by zone, and moved here unchanged so that both renderers show the same shadows.
// Runs on the GE thread.

#include "flat_map.hpp"
#include "frame_matching.hpp"
#include "gl_backend.hpp" // LiveSettings
#include "shadow_figures.hpp"
#include "shadow_geometry.hpp"
#include "ge.hpp"

#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mhf::psp::textures {
class Pack;
}

namespace mhf::psp::shadow {

// Everything a picture's shadows need to be worked out again from its depth (an in-between picture too).
// The renderers' maps: one being drawn for the next flip, the shown flip's, and the one before it, which in-between
// pictures blend with the shown flip's (a monster's own shadow then moves with it, not 30 times a second).
inline constexpr int kMaps = 3;

struct Pass {
    bool valid{};
    std::uint64_t generation{};
    std::uint32_t address{};
    int map{};                               // which of the renderer's kMaps maps holds it
    float proj[6]{}, vz[2]{}, vp[4]{};       // the scene's projection (elements 0, 5, 10, 11, 14, 15), viewport depth, viewport
    float center[3]{}, right[3]{}, up[3]{}, dir[3]{};
    float half{}, darkness{}, drop{};
    float fog[3]{};                          // the game's fog end and scale, and 1 where the shadows fade in it
    float player_center[3]{}, player_half{}; // the player's own map (half 0: none)
    struct Field { // of the atlas, for a character near the camera (shadow_figures.hpp)
        float center[3]{}, half{}; // (half 0: not used)
        float tight{};             // how far from its centre the character reaches, with room for its movement
        float soft{};              // 0 sharp, 1 as soft as in the big map
    };
    Field fields[kFields];         // 0, the player's, is not filled in
    int facing{};                            // which buffer holds the surfaces turned away from the sun
    float facing_motion[12]{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}; // from the eye space they were worked out in to this one's
};

// What a picture mapped, kept for the in-between pictures to map it again with the characters where they are by then.
struct Kept {
    std::uint64_t generation{};
    std::vector<float> vertices; // eye x, y, z and u, v
    std::vector<KeptRange> ranges;
};

// Pieces to draw into a map. Consecutive passes over the same geometry share one upload (`uploaded`).
struct MapGeometry {
    std::span<const float> vertices;
    std::span<const KeptRange> ranges;
    bool uploaded{};
};

// What the renderer knows of the draw being captured once its state was prepared: its texture (the renderer's own
// handle of it, 0: none; KeptRange::texture), where the game's texture coordinates land in it, the render target, and
// what the texture is (Planner::look_at_texture).
struct DrawFacts {
    std::uint64_t texture{};
    float xform[4]{1, 1, 0, 0};
    std::uint32_t target{};
    std::uint64_t texture_hash{};
    float holes{-1.0f};
    int zone{-1};
};

// What a texture is to the shadows: the share of its texels clearly transparent (< 0: not counted) and the zone of a
// map its pack image belongs to (-1: none).
struct TextureLook {
    float holes{-1.0f};
    int zone{-1};
};

// A batch of the game's drawing, for the rules on effects and on what comes after the shadows: the state registers they
// read, and what the renderer worked out for it.
struct Batch {
    bool through{}, clear{}, textured{}, skinned{};
    bool blended{}, depth_test{}, depth_write{};
    std::uint32_t blend_mode{}, blend_fixed_b{};
    std::uint64_t tex_hash{};               // the texture's content hash (0: none)
    std::uint32_t layer{0xFFFFu};           // the game's layer (gpu::DrawInfo::kNoLayer: none)
    std::uint32_t target{};                 // the render target's VRAM offset
    bool moving{true};                      // not one of the map's own textures (Planner::moving)
    bool haze{}, listed{};                  // its texture is a haze, or on one of the shadows' lists (Planner::tags)
    std::uint32_t largest_draw{};           // triangles of the largest single draw in it (0: not counted)
};

// How a see-through effect goes into the mask (Planner::after): covering by its light (a glow, into green) or by its
// alpha (into red), and whether it takes the shade off right down to the ground.
struct MaskUse {
    bool wanted{}, glow{}, lifted{};
};

// What Planner::plan decided beyond the pass: the side shade worked out again (its vertices into buffer pass.facing:
// eye x, y, z, reach and the depth correction, facing_count() shading, clear_count() after them clearing), and the
// scenery's own map, drawn again first when `scenery_redraw` and copied into the pass's map when `scenery_kept` (only
// what is not part of it is then drawn over it).
struct Plan {
    bool facing_new{};
    std::span<const float> facing;
    bool scenery_redraw{};
    Pass scenery_pass;
    MapGeometry scenery;
    bool scenery_kept{};
};

class Planner {
public:
    explicit Planner(LiveSettings &live);
    ~Planner();
    Planner(const Planner &) = delete;
    Planner &operator=(const Planner &) = delete;

    static constexpr int kPlayerMapSize = 1024; // the player's own small map, drawn again for every in-between picture
    static constexpr float kBias = 12.0f, kSoft = 1.0f;

    // The size of the maps at the quality chosen (0 low 2048, 1 medium 4096, 2 high 8192): set when the renderer makes
    // them, and changed when the menu changes it (true: the renderer makes them again at map_size(); the scenery's map is
    // drawn again).
    void set_quality(int quality);
    bool quality_changed();
    [[nodiscard]] bool quality_change_due() const; // quality_changed() would change it
    bool lower_quality();
    [[nodiscard]] int map_size() const { return size_; }
    [[nodiscard]] float reach() const { return reach_; }
    // How many characters may have a field of the atlas next to the player's (shadow_figures.hpp), small ones and large ones:
    // none unless the renderer asks. The rest are in the big map, as all of them are without.
    void set_figure_fields(int small, int large) {
        small_fields_ = small;
        large_fields_ = large;
    }

    // ---- textures and draw state (as the renderer prepares a draw)
    // Which textures really have holes, and which zone of which map a texture is (by the game's own texture: no pack is
    // needed). `pixels` is room for decoding it; `decoded`: it is in there already.
    TextureLook look_at_texture(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, std::uint16_t max_seen_v,
                                std::vector<std::uint32_t> &pixels, bool decoded = false);
    // A batch's texture, by its hash: a haze the shadows are worked out before, and on one of the lists.
    void tags(std::uint64_t tex_hash, bool textured, bool &haze, bool &listed) const;
    // The opaque 3D drawn into a screen-sized target is the scene: its projection, viewport and fog are noted. When 2D
    // drawing starts over it (the HUD), the shadows are worked out and multiplied into what was drawn so far, once per
    // picture: due() says when (and then not again for that picture).
    void note_scene(const gpu::Ge &ge, std::uint32_t address, std::uint64_t frame);
    bool due(std::uint32_t address, std::uint64_t frame);
    // The game's own round shadows under hunters and monsters, which the projected ones replace: not drawn.
    [[nodiscard]] bool hides_round_shadows() const { return live_ != nullptr && live_->shadow.load(std::memory_order_relaxed); }
    bool hidden_round_shadow(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c);

    // ---- the picture's 3D, draw by draw
    void begin_draw(const gpu::DrawInfo &draw, std::uint64_t frame);
    [[nodiscard]] bool capturing() const { return draw_ok_; }
    // A 3D triangle as the GE has it before clipping. `facts` is called once per draw state, at the first triangle that is kept:
    // the renderer prepares the draw's state there and says what it found (DrawFacts).
    template <class Facts> void capture(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c, Facts &&facts) {
        if (!a.has_world || !b.has_world || !c.has_world) return;
        if (first_triangle_) {
            first_triangle_ = false;
            if (!depth_kept(ge)) return;
            if (!facts_known_) {
                facts_ = facts();
                facts_known_ = true;
            }
            if (!start_draw(ge, a, facts_)) return;
        }
        add_triangle(a, b, c);
    }

    // ---- batches, as the renderer draws them
    // The textures drawn in the effects' layers in a zone's first flips are the map's own: not effects.
    bool moving(std::uint32_t layer, std::uint64_t tex_hash, bool through, std::uint64_t frame);
    // A haze in front of the camera (see-through, one alpha), a weather sheet over the scene, or a texture listed as haze:
    // the shadows are worked out before it.
    template <class V> [[nodiscard]] bool is_haze(const Batch &b, std::span<const V> vertices) const {
        return b.haze || camera_haze(b, vertices) || weather_sheet(b);
    }
    // Before a batch is drawn: true when the shadows are to be worked out now, before it (the first haze over the scene;
    // the scene's own view is put back first). `haze` from is_haze().
    template <class V> bool run_before(const Batch &b, std::span<const V> vertices, bool haze, std::uint64_t frame) {
        frame_ = frame;
        const bool next = scene_frame_ == frame_ && done_frame_ != frame_ && on();
        if (next && !haze) {
            std::copy_n(proj_, 6, scene_view_);
            std::copy_n(vz_, 2, scene_view_ + 6);
            std::copy_n(vp_, 4, scene_view_ + 8);
        }
        (void)vertices;
        if (!next || !haze || b.target != scene_address_) return false;
        std::copy_n(scene_view_, 6, proj_); // the sheet has a camera of its own: the depth to read is the scene's
        std::copy_n(scene_view_ + 6, 2, vz_);
        std::copy_n(scene_view_ + 8, 4, vp_);
        done_frame_ = frame_;
        return true;
    }
    // Whether a batch is drawn without writing the depth (an effect the ground behind must keep its shade through).
    template <class V> bool effect(const Batch &b, std::span<const V> vertices);
    // After a batch was sent: whether it goes into the mask of see-through effects as well.
    template <class V> MaskUse after(const Batch &b, std::span<const V> vertices, bool haze, bool effect, std::uint64_t frame);
    // The scene's target (for the renderer's mask), and the flip its shadows were last worked out for.
    [[nodiscard]] std::uint32_t scene_address() const { return scene_address_; }
    [[nodiscard]] std::uint64_t scene_frame() const { return scene_frame_; }
    [[nodiscard]] std::uint64_t done_frame() const { return done_frame_; }

    // ---- working them out
    // Whether this picture's 3D was gathered (the renderer then makes its maps, if it has not yet, and calls plan()).
    [[nodiscard]] bool gathered(std::uint64_t frame) const { return capture_frame_ == frame && !draws_.empty(); }
    void invalidate() { pass_.valid = false; }
    // Works the shadows of the picture in `address` out: the pass to draw them with (pass()) and what to draw first
    // (Plan). False: none this picture.
    bool plan(std::uint32_t address, std::uint64_t frame, Plan &result);
    [[nodiscard]] const Pass &pass() const { return pass_; }
    [[nodiscard]] std::uint64_t generation() const { return generation_; }
    [[nodiscard]] const Kept &kept(std::uint64_t generation) const { return kept_[generation % 3u]; }
    [[nodiscard]] int facing_count(int buffer) const { return facing_count_[buffer]; }
    [[nodiscard]] int clear_count(int buffer) const { return clear_count_[buffer]; }

    // ---- in-between pictures
    // The pieces of `flip`'s picture with a small map (the player's, and the characters' with a field) at moment `t`, each
    // moved from where it was in the flip before (brought into this flip's eye space by `motion`): the rest stays as the flip mapped it. False: nothing
    // to draw (the flip's pieces are gone).
    bool player_between(const Pass &flip, const interpolation::Matrix &motion, float t, MapGeometry &out);

    // Particles face the camera: most of their triangles at one depth (0..65535). The ground's paint, or a solid piece, lies
    // in the scene, its depth changing across it.
    template <class V> static bool facing_camera(std::span<const V> vertices) {
        std::size_t facing = 0, triangles = 0;
        for (std::size_t i = 0; i + 3u <= vertices.size(); i += 3u, ++triangles) {
            const float lo = std::min({vertices[i].z, vertices[i + 1].z, vertices[i + 2].z});
            const float hi = std::max({vertices[i].z, vertices[i + 1].z, vertices[i + 2].z});
            if (hi - lo < 2.0f) ++facing;
        }
        return triangles != 0 && facing * 10u >= triangles * 7u;
    }

private:
    // The draws of one picture that share their matrices: one object.
    struct Group {
        std::array<float, 12> world{}, view{};
        bool skinned{};
        float axis[3][3]{};                      // the world matrix's axes, unscaled, to measure the object in its own frame
        float view_lanes[4][4]{}, axis_lanes[3][4]{}; // both by columns, for add_triangle
        float low[3]{1e30f, 1e30f, 1e30f}, high[3]{-1e30f, -1e30f, -1e30f}; // its bounds in that frame
        float eye_low[3]{1e30f, 1e30f, 1e30f}, eye_high[3]{-1e30f, -1e30f, -1e30f};
        std::uint32_t triangles{};
        std::uint64_t place{};                   // how far it stands from the picture's first object, which the camera does not change
        [[nodiscard]] float size() const {
            return std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2]});
        }
    };
    struct Draw {
        std::uint64_t known_key{};
        std::uint32_t group{}, first{}, count{}, target{};
        std::uint64_t texture{};
        float xform[4]{1, 1, 0, 0};
        std::int32_t func{1}, ref{}, mask{255}, clamp_s{}, clamp_t{};
        bool cutout{};                           // a texture with real holes: leaves, fronds, grass
        bool blended{};                          // layers over the ground, haze: no whole-map shadows from these
        bool translucent{};                      // blended with a texture that fades: clouds, haze, dust
        bool has_holes{};                        // its texture has some clear texels
        std::uint64_t texture_hash{};            // which of the game's textures it uses (0: none)
        int zone{-1};                            // the zone of its pack image
        std::uint32_t vertices{};                // where the game keeps its vertices: the same from one flip to the next
        std::uint32_t fog_color{};
        float fog_low{1e30f}, fog_high{-1e30f}; // how much of its own colour the fog leaves: 1 all, 0 none
        std::uint32_t paint[7]{};                // how it paints: blend, its two fixed colours, colour mask, alpha test, texture function, material
        std::uint8_t listed{};                   // the game's list says what its texture is: 1 air, 2 solid, 3 inside of a cave
        float holes{-1.0f}, alpha_low{255.0f}, alpha_high{0.0f}; // the texture's clear share; the vertices' alpha
        float low[3]{1e30f, 1e30f, 1e30f}, high[3]{-1e30f, -1e30f, -1e30f}; // its bounds in the object's frame
        [[nodiscard]] float size() const { return std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2]}); }
        [[nodiscard]] float height() const { return high[1] - low[1]; }
        [[nodiscard]] float width() const { return std::max(high[0] - low[0], high[2] - low[2]); }
    };
    struct Range { // what of the picture goes into the map
        std::uint32_t draw{}, first{}, count{};
    };
    // Scenery that is not looked at again: picking its triangles up is the dearest part of the shadows, and between two rounds of
    // the side shade nothing needs them once its shadows are kept. By its vertices, texture and place among the objects.
    struct KnownPiece {
        float low[3]{}, high[3]{};
        std::uint32_t triangles{};
    };
    // The round shadows' image is a corner of a texture the game shares with dust and other effects. Some monsters' are
    // drawn from that same corner in other ways (white over a dark image, opaque, writing the depth): what is drawn from only
    // that corner, blended over, and comes out as dark as a round shadow is one too. Dust from the same image stays: it comes
    // out light. Learnt again in each zone, as each map has its own texture at that address.
    struct BlobCorner {
        float u0{1e9f}, v0{1e9f}, u1{-1e9f}, v1{-1e9f};
        std::vector<std::uint32_t> texels;
        std::uint32_t width{}, height{};
        float shade[3]{1.0f, 1.0f, 1.0f}; // the image's colour there, weighted by its alpha
        std::unordered_map<std::uint64_t, std::array<float, 3>> cells; // the shade of other places of its size, by where
    };

    [[nodiscard]] bool on() const { return live_->shadow.load(std::memory_order_relaxed); }
    bool depth_kept(const gpu::Ge &ge);
    bool start_draw(const gpu::Ge &ge, const gpu::Vertex &a, const DrawFacts &facts);
    void add_triangle(const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c);
    static void blob_shade(BlobCorner &k) { blob_shade(k, k.u0, k.v0, k.u1, k.v1, k.shade); }
    static void blob_shade(const BlobCorner &k, float u0, float v0, float u1, float v1, float *shade);
    bool hidden_round_shadow_rule(const gpu::Ge &ge, const gpu::Vertex &a);
    void forget_scenery();
    [[nodiscard]] bool paused(std::chrono::steady_clock::time_point now) const;
    // Gives each of `kept`'s player pieces its partner in `older` (pairs_): the same model, the nearest once `motion`
    // brings it into `kept`'s eye space, no farther than `reach`.
    void pair_player_pieces(const Kept &kept, const Kept &older, const interpolation::Matrix &motion, float reach);
    // The same for the characters with a field, each one's pieces by their order. -2: none is to be looked for.
    void pair_figures(const Kept &kept, const Kept &older, const interpolation::Matrix &motion);
    // Which characters are in the picture, and which have a field of the atlas (figures_, figure_of_), with where it lies (`p`).
    void place_figures(const Group *hunter, const float *world_origin, Pass &p);
    // A see-through sheet hanging right in front of the camera. It writes depth, which would hide the scene from the shadows, and
    // the game needs that depth: it keeps what comes next from showing. So the shadows are worked out before it.
    template <class V> static bool camera_haze(const Batch &b, std::span<const V> vertices) {
        if (!b.blended || !b.depth_test || !b.depth_write) return false;
        // One alpha for the whole sheet: layers of ground fade from vertex to vertex.
        return !vertices.empty() && std::all_of(vertices.begin(), vertices.end(), [&](const V &v) {
            return v.color[3] < 200u && v.color[3] == vertices.front().color[3] && v.inv_w > 1.0f / 60.0f;
        });
    }
    // The game's layers 8 and on (its weather: a swamp's mist coming down, a sandstorm) are drawn over the shadows, as a haze is:
    // they veil them as they veil the rest of the picture.
    static bool weather_sheet(const Batch &b) {
        return b.layer != gpu::DrawInfo::kNoLayer && b.layer >= 8u && !b.through && !b.depth_write && b.blended;
    }
    template <class V> bool mask_wanted(const Batch &b, std::span<const V> vertices, bool effect);
    [[nodiscard]] const std::string &zone_name() const;

    LiveSettings *live_;
    std::uint64_t frame_{};
    std::unordered_map<std::uint32_t, BlobCorner> blob_corners_; // by texture address, for the zone zone_
    // The textures drawn in the effects' layers in a zone's first flips: the map's own (the jungle sorts its plants there,
    // swaying, so they move every flip too), not effects, which come later.
    std::unordered_set<std::uint64_t> fx_map_textures_;
    int fx_zone_ = -2;
    std::uint64_t fx_zone_frame_{};
    // The batch mask_wanted last took: its layer, whether it was one of the map's own textures, and its blending.
    std::uint32_t mask_layer_ = 0xFFFFu;
    bool mask_moving_ = true;
    std::uint32_t mask_blend_mode_{};
    // How much of the scene's solid ground and models (triangles that keep their depth) is drawn so far in this picture, and in
    // all of the last one: the mask takes no effect drawn before most of it. The backdrop (sky, far mountains, the night's
    // haze) is drawn first, often close to the camera, and would lighten the shade of whatever stands in front of it later.
    std::size_t solid_now_{}, solid_last_{};
    bool solid_before_{true};
    std::uint64_t solid_frame_{};
    std::unordered_map<std::uint32_t, int> zone_by_texture_; // LiveSettings::shadow_zone_textures
    std::unique_ptr<textures::Pack> zone_keys_;
    std::vector<std::string> zone_names_;
    int zone_{-1}, zone_next_{-1}, zone_votes_{}; // the zone the game is in, and the one that may follow it
    std::chrono::steady_clock::time_point last_scene_{}; // when the last 3D scene was mapped
    int floor_zone_{-1};        // the zone floor_ was taken in
    float floor_{};             // the height of the ground in it, from the world's origin: the hunter's feet on arrival
    std::vector<std::uint32_t> zone_triangles_; // how many textures of each zone are on the screen
    std::vector<int> zone_totals_;              // and how many it has
    std::vector<std::pair<int, std::uint64_t>> zone_seen_;
    bool draw_ok_{}, first_triangle_{}, light_ok_{};
    // Nine in ten draws have the very state of the one before (DrawInfo::same_state): its group, facts and Draw are theirs too.
    bool group_known_{}, facts_known_{}, like_known_{};
    DrawFacts facts_;
    Draw like_;
    std::uint32_t group_{}, scene_address_{};
    std::uint64_t capture_frame_{}, scene_frame_{}, done_frame_{}, generation_{};
    std::vector<Group> groups_;
    std::vector<Draw> draws_;
    std::vector<float> vertices_; // eye x, y, z and u, v
    std::vector<Range> ranges_;
    std::unordered_set<std::uint64_t> list_air_, list_solid_, list_cave_, list_haze_; // LiveSettings::shadow_*_textures
    bool sliders_in_cave_{};    // the size limits were last set for a cave
    std::vector<float> depths_;          // the depth (0..1) each captured vertex was drawn with; < 0: not known
    float scene_view_[12]{};             // projection, viewport depth and viewport of the last draw of the scene itself
    float draw_vz_[2]{};                 // the viewport depth of the draw being captured
    std::uint32_t draw_vertices_{};      // and where its vertices are
    std::uint32_t light_colours_[4]{};
    bool night_{};                       // the zones' suns are for the day: at night the game's own light stays
    int night_pictures_{};
    bool night_settled_{};
    std::uint32_t skipped_{};            // draws of the picture left out for not writing the depth
    FlatMap<KnownPiece> known_;
    // Those left out in this picture and in the one before, as they were drawn: in that order they are found without the table,
    // whose places lie all over the memory.
    std::vector<std::pair<std::uint64_t, KnownPiece>> left_now_, left_before_;
    std::size_t left_next_{};
    // Zone 6 of the fortress: the textures taken for air there, drawn without depth (their clear parts hid the shade behind them).
    std::unordered_set<std::uint64_t> air_textures_;
    int air_zone_{-1}; // the zone they were gathered in: they stay for it, the kept scenery leaving pieces out
    bool leave_known_{};
    std::uint32_t left_known_{};
    int known_zone_{-2};
    float fog_[2]{};                 // the game's fog end and scale, from the scene's last draw with fog
    std::uint64_t fog_frame_{~0ull}; // the picture it was taken in
    std::vector<std::uint32_t> sources_; // for each captured vertex, its point (shared points, for smooth normals)
    std::vector<float> normals_, facing_; // eye x, y, z and how much sun the surface faces
    FlatMap<std::uint32_t> points_; // by place: its number, from 1
    std::vector<std::int8_t> draw_sides_; // by draw: 1 or -1, the side its corners' order makes the outside; 0: none
    std::unordered_map<std::uint64_t, std::int8_t> piece_sides_; // an upright piece's, kept by its known key for the zone
    int piece_sides_zone_ = -2;
    // The order of the corners that is the outside all over the zone (1 or -1), once enough of it was seen to tell; 0: not
    // told yet; 2: the zone's scenery keeps no one order, each piece is judged from the camera (Planner::plan, outside).
    int zone_order_ = 0;
    bool zone_order_final_ = false;   // told: not asked again while the zone lasts
    bool zone_flat_by_piece_ = false; // with an order: flat pieces are judged one by one all the same
    FlatMap<std::int8_t> edges_;            // room for telling it
    std::vector<std::uint8_t> solid_;       // by draw: takes the side shade
    std::uint64_t piece_sides_since_ = 0; // the flip the zone came at: nothing is kept for a moment after it
    bool sides_built_settling_ = false;    // the side shade in use was worked out within that moment
    static constexpr std::uint64_t kSidesSettle = 20; // flips, two thirds of a second
    int facing_count_[2]{};                // by buffer: a picture keeps its own triangles while the next ones are made
    int clear_count_[2]{};                 // and after them, the listed pieces of the air: no shadow falls on those
    int facing_held_{}, facing_age_{};     // the buffer in use, and for how many flips it has been reused
    // How many flips the side shade is reused for at most. Worked out again it costs a few ms, and each time an in-between picture
    // came late (a small jolt, several a second at 3). Each piece keeps its side wherever the camera is, so it may last longer.
    // MHF_SHADOW_FACING_FLIPS (0: worked out at every flip) and MHF_SHADOW_FACING_TURN (degrees), for measuring what keeping it hides.
    // (Read when first asked for, not as the program loads: the console sets its variables after that.)
    static int facing_flips() {
        static const int flips = std::getenv("MHF_SHADOW_FACING_FLIPS") != nullptr ? std::atoi(std::getenv("MHF_SHADOW_FACING_FLIPS")) : 90;
        return flips;
    }
    static float facing_turn() { // the cosine
        static const float degrees = std::getenv("MHF_SHADOW_FACING_TURN") != nullptr ? static_cast<float>(std::atof(std::getenv("MHF_SHADOW_FACING_TURN"))) : 9.936f;
        return std::cos(degrees * 3.14159265f / 180.0f);
    }
    bool facing_reusable_{};
    int facing_zone_ = -2; // the zone it was worked out in
    interpolation::Matrix facing_eye_{};       // the eye space it was worked out in, seen from the scenery's model
    float facing_dir_[3]{};
    float light_[3]{}, proj_[6]{}, vz_[2]{}, vp_[4]{};
    float reach_{16000.0f}, bias_{kBias}, drop_{8000.0f}, soft_{kSoft}, min_elevation_{35.0f};
    int size_{4096};
    int quality_used_{2};
    int quality_most_{2}; // what there is memory for
    int quality_asked_{-1}; // the menu's, last looked at
    int cur_{};
    Pass pass_;
    Kept kept_[3];        // by generation: the flip shown, the one before it, and the one being drawn
    std::vector<float> between_;  // an in-between picture's player pieces (their vertices, moved to this moment)
    std::vector<std::size_t> between_order_; // scratch: the player's pieces of an in-between picture
    std::vector<KeptRange> between_ranges_; // offsets into between_
    // Each kept piece's partner in the flip before (an index into its ranges, or -1), for the flip of generation pairs_generation_.
    std::vector<std::int32_t> pairs_;
    std::uint64_t pairs_generation_{~0ull};
    std::vector<std::pair<std::uint64_t, std::uint32_t>> pair_index_; // the flip before's pieces by model, sorted
    std::vector<std::array<float, 3>> pair_centres_;                   // and where each is, in the newer eye space
    std::vector<std::uint8_t> pair_state_;                             // 0 not worked out, 1 free, 2 taken
    // The scenery seen so far in this zone, in the frame of one of its pieces (the game only draws what the camera sees, and
    // keeps the camera in every matrix), and its map, drawn again only when it has to be.
    std::vector<float> seen_vertices_;              // x, y, z and u, v in that frame
    std::vector<KeptRange> seen_ranges_;
    std::unordered_set<std::uint64_t> seen_keys_;
    std::unordered_set<std::uint32_t> seen_anchor_; // the vertices of the pieces that give the frame
    std::vector<float> seen_eye_vertices_; // the same vertices in the current eye space, for rebuilding the map
    bool seen_built_{}, seen_grew_{};
    int seen_age_{}, seen_doubts_{};
    float seen_center_[3]{}, seen_right_[3]{}, seen_up_[3]{}, seen_dir_[3]{};
    std::vector<std::uint32_t> player_groups_;
    int small_fields_{-1}, large_fields_{}; // -1: the renderer has no atlas
    FigureFields figure_fields_;
    HunterFinder hunter_finder_;
    ShadowChanges shadow_changes_;
    std::vector<HunterFinder::Object> skinned_; // the picture's skinned objects, and which they are
    std::vector<const Group *> skinned_groups_;
    std::vector<Figure> figures_;
    std::vector<std::int32_t> figure_of_; // by group: the figure it belongs to, or -1
    struct FigureBox {
        std::uint32_t group{};
        float low[3]{}, high[3]{};
        std::vector<std::pair<std::uint64_t, std::uint32_t>> textures; // and how many corners each has
    };
    std::vector<FigureBox> figure_boxes_;
    // The textures taken for effects. Not a thread_local: one with a destructor is freed wrongly as its thread ends on the PS5.
    std::unordered_set<std::uint64_t> told_effects_;
};

// ---------------------------------------------------------------- batches

// Effects (a weapon's glow, a monster's roar): a few see-through triangles that never get near opaque, written into the
// depth all the same. The shadows are worked out against the depth, so where an effect stood the ground behind it lost its
// shade. Drawn without writing depth they look the same, and the ground keeps it. Not the pieces on the shadows' lists, not
// the characters, and nothing large: veils over the mouths of caves and the foam on the sand take more triangles. Counted by
// draw: an effect is often drawn in a few layers alike, which join in one batch. An effect that fades in and out keeps being
// one at its most opaque: a monster's roar wrote depth there, and its square took the shade of where it stood.
template <class V> bool Planner::effect(const Batch &b, std::span<const V> vertices) {
    if (!on()) return false;
    if (b.through || !b.textured || vertices.empty()) return false;
    if (b.clear || !b.blended || !b.depth_test || !b.depth_write) return false;
    if (air_textures_.count(b.tex_hash) != 0) return true; // zone 6 of the fortress: what is air there
    // What the game sorts into its layers 6 and on (after the ground in 3 and the characters in 5: a monster's burst of snow in
    // 6, sparks and glows in 7) is an effect from its first picture, however opaque and however big its batch: the burst of
    // snow is at its most opaque when it is biggest, and the shade showed on it until it faded. But the map's own textures
    // there (the jungle's plants), and characters fading out.
    if (b.moving && b.layer != gpu::DrawInfo::kNoLayer && b.layer >= 6u && !b.skinned) {
        told_effects_.insert(b.tex_hash);
        return true;
    }
    if (b.haze || b.listed) return false;
    const std::size_t count = vertices.size();
    if ((b.largest_draw != 0 ? b.largest_draw : count / 3u) > 16u) return false;
    if (b.skinned) return false;
    std::uint8_t most = 0;
    for (const V &v : vertices) most = std::max(most, v.color[3]);
    // An effect fades in and out: once its texture was taken for one, it stays one at its most opaque too (but not in a large batch).
    // Not the map's own (a cave's shaft of light): what is culled of it takes its batch across that size from picture to picture.
    if (most >= 200 && (!b.moving || told_effects_.count(b.tex_hash) == 0 || count / 3u > 64u)) return false;
    told_effects_.insert(b.tex_hash);
    return true;
}

// A see-through effect that keeps no depth (a splash, dust), drawn before the shadows of its scene: what it covers is
// written down, for the shade of the ground behind it not to show through. `effect`: one of ours, drawn without depth.
template <class V> bool Planner::mask_wanted(const Batch &b, std::span<const V> vertices, bool effect) {
    // What the game sorts into its effects' layers (6 and on) is an effect, whatever its size or alpha, and drawn after the
    // scene: none of the guesses below are needed for it (but characters fading out, which come there too).
    if (b.moving && b.layer != gpu::DrawInfo::kNoLayer && b.layer >= 6u) {
        const bool fx = !b.through && !b.clear && b.blended && !b.skinned;
        if (fx) {
            mask_blend_mode_ = b.blend_mode;
            mask_layer_ = b.layer;
            mask_moving_ = true;
        }
        return fx;
    }
    const std::size_t triangles = vertices.size() / 3u;
    const std::uint32_t largest = b.largest_draw != 0 ? b.largest_draw : static_cast<std::uint32_t>(triangles);
    // Blended over what is behind, or a glow added to it (a fixed factor for what is behind: an ice spray, a flash).
    std::uint32_t behind = (b.blend_mode >> 4u) & 0xFu;
    // A fixed factor for what is behind adds light only when it keeps all of it; one that dims it is a shade, not a glow.
    const std::uint32_t fix_b = b.blend_fixed_b;
    if (behind == 10u && ((fix_b & 0xFFu) < 0xF0u || ((fix_b >> 8u) & 0xFFu) < 0xF0u || ((fix_b >> 16u) & 0xFFu) < 0xF0u)) behind = 0u;
    const bool see_through = !b.through && !b.clear && b.blended && b.depth_test && !b.skinned && (behind == 3u || behind == 10u);
    // Small draws (a particle each), however many: an ice spray or a snowstorm is hundreds of them in one batch.
    if (!see_through || triangles > 1024u || largest > 24u) return false;
    // An effect fades in and out: its vertices are never all opaque. What the game paints on the ground (the snow and mud of
    // a village) is: whole, and drawn every picture.
    std::uint8_t most = 0;
    for (const V &v : vertices) most = std::max(most, v.color[3]);
    // Particles face the camera: each of their triangles at one depth. The ground's paint lies along the ground, its depth
    // changing across it. A fresh puff of dust is still opaque, so the facing tells them apart where the fading cannot.
    const bool particles = facing_camera(vertices);
    // A glow is light added, never the ground's paint: opaque vertices or not, it is an effect.
    if (!effect && (b.depth_write || (most >= 250 && behind != 10u && !particles))) return false;
    // Drawn before a quarter of the scene's solid ground and models: the backdrop, not an effect in front of them.
    if (!solid_before_) return false;
    mask_blend_mode_ = b.blend_mode;
    mask_layer_ = b.layer;
    mask_moving_ = b.moving;
    return true;
}

template <class V> MaskUse Planner::after(const Batch &b, std::span<const V> vertices, bool haze, bool effect, std::uint64_t frame) {
    frame_ = frame;
    if (b.target == scene_address_ && !haze) {
        if (solid_frame_ != frame_) {
            solid_frame_ = frame_;
            solid_last_ = solid_now_;
            solid_now_ = 0;
        }
        // What keeps its depth: the scene's solid ground and models.
        if (!effect && !b.through && b.depth_write && b.depth_test) solid_now_ += vertices.size() / 3u;
    }
    solid_before_ = solid_frame_ == frame_ ? solid_now_ * 4u >= solid_last_ : false;
    MaskUse use;
    if (!haze && scene_frame_ == frame_ && done_frame_ != frame_ && b.target == scene_address_ && on() && mask_wanted(b, vertices, effect)) {
        use.wanted = true;
        use.glow = ((mask_blend_mode_ >> 4u) & 0xFu) == 10u;
        // What the game draws in its effects' layers is never paint lying on the ground: like a glow, it takes the shade off right
        // down to the ground (a burst of snow thrown up from it).
        use.lifted = use.glow || (mask_moving_ && mask_layer_ != gpu::DrawInfo::kNoLayer && mask_layer_ >= 6u);
    }
    return use;
}

} // namespace mhf::psp::shadow
