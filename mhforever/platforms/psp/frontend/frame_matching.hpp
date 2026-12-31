#pragma once

// Frame interpolation, second design (docs/05-runtime-hle.md §6): the game simulates 30 frames a second, and the
// pictures in between draw the older frame's draws again with their transforms blended toward the newer frame's. This
// part is independent of the backend: it recognises a draw of one frame in the next, works out how the camera moved,
// decides whether two frames may be blended at all, and blends matrices.
//
// Ported from Yakumo's frame interpolation (TeamGDB/Yakumo, profiles/mhp3rd/host/gpu/frame_interpolation.*, MIT;
// see THIRD_PARTY.md), which interpolates MHP3rd: the same kind of engine as MHFU, which also keeps its view matrix
// fixed and puts the camera into every world matrix. The camera's motion is found by pokke's vote instead of Yakumo's
// median (theguyser/pokke, profiles/mhp2g, MIT). Matrices are column-major 4x4, as there.

#include "backend.hpp"

#include <array>
#include <cstdint>
#include <limits>
#include <vector>

namespace mhf::psp::interpolation {

using Matrix = std::array<float, 16>; // column-major

// What matching and blending need to know about one draw.
struct DrawSummary {
    // Identity: the same object drawn in two frames reads the same vertices and indices from the same addresses with
    // the same vertex type and texture. Draws with the same identity (instances of one mesh) pair up in the order the
    // frame draws them, then by where they are (Matcher::pair_nearest_instances).
    std::uint32_t vertex_address{}, index_address{}, vertex_type{}, texture_address{}, count{};
    std::uint8_t primitive{};
    std::uint32_t target{}; // the framebuffer drawn into
    std::uint64_t key_hash{};
    std::array<float, 3> eye_translation{}; // the translation of view times world
    // The sum of the world positions of the draw's 3D triangles' points, and how many: where its geometry is. Instances
    // of one mesh that share their world matrix (skinned models placed by their bones, particles placed by their
    // vertices: Freedom's villagers, herds and falling petals) differ only there.
    std::array<float, 3> world_sum{};
    std::uint32_t world_points{};
    // The box around those points (valid once world_points is not 0): how big the draw is.
    std::array<float, 3> world_low{}, world_high{};
    bool perspective{}; // transformed through a perspective projection, and not a clear
    // A perspective draw into the framebuffer the frame showed: only these are blended; 2D, interface, orthographic
    // draws, clears and render-to-texture passes are shown as the frame drew them.
    bool eligible{};
    bool skinned{};
    std::uint32_t commands{1}; // how many of the game's drawing commands it is (Replay::record_draw)
    std::uint32_t layer{0xFFFFu}; // the game's layer of the draw (gpu::DrawInfo::kNoLayer: none)
    Matrix world{}, view{}, projection{};
    Matrix eye{}; // view times world, worked out once (summarize): matching and replaying need it several times a flip
};

DrawSummary summarize(const gpu::DrawInfo &draw);
// Adds a triangle's three world points to where the draw's geometry is (world_sum, world_points, its box).
inline void add_world_points(DrawSummary &d, const float *a, const float *b, const float *c) noexcept {
    for (const float *v : {a, b, c}) {
        for (std::size_t k = 0; k < 3u; ++k) {
            d.world_sum[k] += v[k];
            if (d.world_points == 0u || v[k] < d.world_low[k]) d.world_low[k] = v[k];
            if (d.world_points == 0u || v[k] > d.world_high[k]) d.world_high[k] = v[k];
        }
        ++d.world_points;
    }
}
// add_world_points for many triangles of one draw: the same sums and box, kept at hand until done() puts them back.
class WorldPoints {
public:
    explicit WorldPoints(DrawSummary &d) : draw_(d), points_(d.world_points) {
        constexpr float far = std::numeric_limits<float>::infinity();
        for (std::size_t k = 0; k < 3u; ++k) {
            sum_[k] = d.world_sum[k];
            low_[k] = points_ != 0u ? d.world_low[k] : far;
            high_[k] = points_ != 0u ? d.world_high[k] : -far;
        }
    }
    void add(const float *point) noexcept {
        const float p[4] = {point[0], point[1], point[2], 0.0f};
        for (std::size_t k = 0; k < 4u; ++k) {
            sum_[k] += p[k];
            low_[k] = p[k] < low_[k] ? p[k] : low_[k];
            high_[k] = p[k] > high_[k] ? p[k] : high_[k];
        }
        ++points_;
    }
    void done() noexcept {
        if (points_ == draw_.world_points) return;
        for (std::size_t k = 0; k < 3u; ++k) {
            draw_.world_sum[k] = sum_[k];
            draw_.world_low[k] = low_[k];
            draw_.world_high[k] = high_[k];
        }
        draw_.world_points = points_;
    }

private:
    DrawSummary &draw_;
    std::uint32_t points_;
    float sum_[4]{}, low_[4]{}, high_[4]{};
};

// The same draw in a world whose units are `scale` times smaller, for a game that does not draw in centimetres, which every
// limit here is in. The points it is drawn with are to be multiplied by `scale` too; it lands on the same pixels.
void rescale(DrawSummary &draw, float scale) noexcept;
// Marks the perspective draws into `displayed` eligible.
void mark_eligible(std::vector<DrawSummary> &draws, std::uint32_t displayed) noexcept;
[[nodiscard]] bool is_orthographic(const Matrix &projection) noexcept;

// How two consecutive frames' draws correspond.
struct Matching {
    // For each draw of the older frame: the index of the same draw in the newer frame, kNoPartner, or kFollowCamera
    // for a pair whose own motion is not believable (it is then moved with the camera only).
    std::vector<std::int32_t> newer_of;
    static constexpr std::int32_t kNoPartner = -1;
    static constexpr std::int32_t kFollowCamera = -2;
    std::uint32_t eligible_older{}, eligible_newer{}, matched{};
    std::uint32_t rejected{}, rejected_shared{}; // pairs given up (moved too far on their own), and of a shared mesh
    struct Refused {
        std::uint32_t older, newer;
        float distance;
    };
    std::vector<Refused> refused;                // those pairs
    std::uint32_t followed{};                    // flat effects that moved past max_flat_effect_motion and were believed
    float max_followed_motion{};
    std::uint32_t reordered{};                   // flat effects paired otherwise than in the order they are drawn
    float max_effect_turn{};                     // the most one that keeps its partner turned, in degrees
    std::uint32_t repaired{};                    // instances given a nearer partner than drawing order's
    std::uint32_t too_many_instances{};          // meshes with more instances than the cap: left in drawing order
    float max_own_motion{}, max_rejected_motion{};
    // How the camera moved, as the motion of eye space: for scenery that stands still, newer eye = camera * older eye.
    bool camera_found{};
    std::uint32_t objects{};                     // distinct pairs of eye matrices among the pairs
    // Votes for the camera's motion, of those asked: each object asked weighs the square root of its pairs of draws.
    std::uint32_t camera_votes{}, camera_voters{};
    // Diagnosis (CutThresholds::diagnose): the candidate most objects of all agree with (scenery, instances included),
    // and whether the camera chosen disagrees with it, and by how many objects.
    bool camera_off_crowd{};
    std::uint32_t crowd_votes{}, camera_crowd_votes{}, crowd_voters{};
    float camera_angle_degrees{}, camera_distance{};
    Matrix camera{};
    const char *cut{}; // why the two frames must not be blended, or null
    bool continued{};  // blended only because the motion continues the previous pair's
};

// Thresholds for telling a camera cut or a scene change from motion.
struct CutThresholds {
    float min_matched_fraction{0.5f}; // of the newer frame's eligible draws
    float max_camera_angle_degrees{30.0f};
    float max_camera_distance{200.0f}; // world units the camera moves in one frame
    // Motion that continues the previous pair's is not a cut even past the limits above (a camera turned fast with
    // the stick): the limits become the previous pair's times `continuous_growth` plus a margin, up to the max.
    float continuous_growth{1.5f};
    float continuous_angle_margin_degrees{6.0f};
    float continuous_distance_margin{60.0f};
    float max_continuous_angle_degrees{75.0f};
    float max_continuous_distance{800.0f};
    // A pair that moved more than this in eye space beyond the camera's motion is two different objects. 0: off.
    // A leaping monster moves further than 120 a flip (Rajang, measured 2026-12-14 on the PS5: at 120 its leaps were
    // refused and followed the camera only, at the game's 30 pictures a second); the herd test's animals swap at 600.
    float max_own_motion{480.0f};
    // A flat drawing of a shared mesh that is not skinned (an effect: sparks, dust, bolts; the game redraws a pool of
    // them, one vanishing here and the next appearing there, each flip at another size) that moved more than this is
    // another one too: blended, it would sweep across the picture. Khezu's lightning (measured 2026-12-15 on the PS5):
    // flat, 170-400 across, about 300 from the one it would pair with. 0: off.
    float max_flat_effect_motion{60.0f};
    // But a big one may go further, up to this share of its size, and one that keeps on as it moved and grew in the flip
    // before, its way and its size at most `flat_effect_steady` off: the dust of a monster that leaps ahead (Freedom Unite's
    // Teostra, 2026-12-30 on the PS5: 324, 461, then 599 across, 111 a flip) was refused at every flip and stepped 30 times
    // a second. Khezu's bolts jump by 0.7 of their size and more.
    float flat_effect_share{0.4f};
    float flat_effect_steady{0.2f};
    // One that turned further is another one too: the sheets of a cloud stand in one place, each turned its own way.
    float max_flat_effect_turn_degrees{60.0f};
    // Fewer matched draws than min_matched_fraction of the fuller frame are still no cut when that many of the emptier one's
    // matched and at least this many pairs stood still but for the camera: a big monster that leaves the view takes two thirds
    // of the draws with it (Teostra: 234 of 343).
    std::uint32_t min_still_pairs{8u};
    // Nor are they one when nearly everything drawn before is drawn again, and there was a picture's worth of it: something only
    // came in (Chameleos, 2026-12-30 on the PS5: 212 of 214 found again among 431, the camera at rest).
    float min_kept_fraction{0.9f};
    std::uint32_t min_kept_draws{64u};
    // The other way round (it goes again: 211 of 433 left) only with more draws and the camera at rest: the hunter alone, somewhere
    // else, was all drawn before too.
    std::uint32_t min_left_draws{128u};
    float max_left_camera_distance{10.0f};
    float max_left_camera_angle_degrees{1.0f};
    // Instances of one mesh paired by where they are, once the camera's motion is taken out (up to this many).
    bool nearest_instances{true};
    std::uint32_t max_nearest_instances{256u}; // Freedom draws up to 93 falling petals, and its herds, as one mesh
    // Also count every object's agreement with the candidates (Matching::camera_off_crowd), for the log only.
    bool diagnose{false};
};

class Matcher {
public:
    // Pairs `older`'s eligible draws with `newer`'s and decides whether the frames may be blended. Each call is taken
    // to follow the previous one: a pair that was blended lets the next one continue its motion.
    const Matching &match(const std::vector<DrawSummary> &older, const std::vector<DrawSummary> &newer,
                          const CutThresholds &thresholds);
    void forget_motion() noexcept {
        previous_blended_ = false;
        has_previous_camera_ = false;
        moved_.clear();
    }

    static std::uint64_t hash_of(const DrawSummary &draw) noexcept;
    static std::array<float, 3> eye_translation_of(const DrawSummary &draw) noexcept;

private:
    struct Key {
        std::uint32_t vertex_address, index_address, vertex_type, texture_address, count;
        std::uint8_t primitive;
        bool operator==(const Key &) const = default;
    };
    static Key key_of(const DrawSummary &draw) noexcept;
    // One key of the newer frame: its first and last draw, chained in drawing order, and the next one to hand out;
    // first < 0 marks an empty slot. Also the older frame's draws of the key.
    struct Slot {
        Key key{};
        std::int32_t first{-1}, last{-1}, cursor{-1};
        std::uint32_t newer_count{};
        std::uint32_t older_count{};
        std::int32_t older_first{-1}, older_last{-1};
    };
    void pair_nearest_instances(const std::vector<DrawSummary> &older, const std::vector<DrawSummary> &newer,
                                const CutThresholds &thresholds);

    // How each flat effect of the frame before (its newer one, now the older) moved and grew into it beyond the camera's motion.
    struct Moved {
        bool known{};
        std::array<float, 3> way{}, grown{};
    };
    std::vector<Moved> moved_, moved_now_;

    std::vector<Slot> slots_;
    std::vector<std::int32_t> next_, older_slot_, older_next_;
    std::vector<std::uint8_t> done_slot_;
    // A pair of instances as one sortable key: its distance's bits (a float that is never negative sorts like its bits),
    // then the older and the newer instance's place, so ties keep drawing order.
    std::vector<std::uint64_t> candidates_;
    std::vector<std::array<float, 3>> instance_from_, instance_to_;
    std::vector<std::array<std::array<float, 3>, 3>> instance_axes_from_, instance_axes_to_;
    std::vector<std::int32_t> instance_older_, instance_newer_, instance_partner_, instance_place_;
    std::vector<std::uint8_t> instance_taken_;
    // The camera vote's lists (match), kept from frame to frame for their memory: the objects (pairs of eye matrices)
    // and those already seen by hash, the motions voted for and the objects voting.
    struct Object {
        Matrix motion;
        bool single;
        std::uint32_t draws;
    };
    struct SeenObject {
        std::uint64_t hash;
        std::int32_t index;
    };
    using ProbePositions = std::array<std::array<float, 3>, 5>;
    struct Voter {
        ProbePositions probes;
        std::uint32_t votes; // the square root of the object's pairs of draws, at least 1
    };
    std::vector<Object> objects_;
    std::vector<SeenObject> seen_;
    std::vector<const Object *> singles_, all_;
    std::vector<Matrix> motions_;
    std::vector<Voter> voters_;
    Matching result_;
    bool previous_blended_{};
    float previous_angle_degrees_{}, previous_distance_{};
    bool has_previous_camera_{};
    Matrix previous_camera_{}; // the last pair's camera motion, which breaks a tie between candidates
};

// Blends two affine transforms: each basis vector keeps a length between the two while its direction turns, and the
// translation moves linearly. t = 0 gives a, 1 gives b.
[[nodiscard]] Matrix blend_affine(const Matrix &a, const Matrix &b, float t) noexcept;
[[nodiscard]] Matrix multiply(const Matrix &a, const Matrix &b) noexcept; // a after b
[[nodiscard]] Matrix blend_linear(const Matrix &a, const Matrix &b, float t) noexcept;
[[nodiscard]] float rotation_angle_degrees(const Matrix &a, const Matrix &b) noexcept;
[[nodiscard]] bool affine_inverse(const Matrix &m, Matrix &out) noexcept;
[[nodiscard]] Matrix identity() noexcept;
// A GE 4x3 matrix (column-major, translation last) as a 4x4.
[[nodiscard]] Matrix from_4x3(const std::array<float, 12> &m) noexcept;

// A texture offset between two frames. A scroll moves it a little each frame; a flipbook (fire, smoke) moves it to the
// next cell of an atlas at once, and blending that would sweep across the cells in between. Steps below `max_scroll`
// are scrolling and blended; bigger ones hold the older offset.
inline constexpr float kMaxScrollStep = 0.1f;
[[nodiscard]] inline bool scrolls(float from, float to, float max_scroll = kMaxScrollStep) noexcept {
    const float step = to > from ? to - from : from - to;
    return step < max_scroll;
}
[[nodiscard]] float blend_offset(float from, float to, float t, float max_scroll = kMaxScrollStep) noexcept;

// A rigid motion taken apart so that it can be followed part of the way: a turn about an axis through a centre, and a
// slide along that axis. Following a camera that orbits its target a fraction of the way keeps every point on its
// arc, where blending matrices would cut across the arc and pull distant scenery in.
struct RigidMotion {
    bool valid{};
    float angle{}; // radians
    std::array<float, 3> axis{0.0f, 1.0f, 0.0f};
    std::array<float, 3> centre{};
    std::array<float, 3> slide{};
    std::array<float, 3> translation{};
    Matrix inverse{};
};
[[nodiscard]] RigidMotion rigid_motion(const Matrix &m) noexcept;
[[nodiscard]] Matrix rigid_at(const RigidMotion &motion, float t) noexcept; // 0 the identity, 1 the motion

// Where a draw is between two frames, in eye space (view times world), when the camera moved by `camera`: its own
// motion is blended in the older frame's eye space and the camera's motion is followed along its arcs.
[[nodiscard]] Matrix blend_eye(const Matrix &older, const Matrix &newer, const RigidMotion &camera, float t) noexcept;

// The motion that takes `older` to `newer` in eye space (newer = motion * older), when it is rigid (a turn and a move,
// no change of scale or shear): what a draw that moved only with the camera, or moved as one piece, went through.
// False when it is not rigid.
[[nodiscard]] bool rigid_between(const Matrix &older, const Matrix &newer, RigidMotion &out) noexcept;
// Where such a draw is at `t`: `older` carried part of the way along its own motion's arc. Scenery that stood still
// moved exactly as the camera did, so it follows the camera's true arc whatever motion the camera vote found.
[[nodiscard]] Matrix follow_rigid(const Matrix &older, const RigidMotion &motion, float t) noexcept;

} // namespace mhf::psp::interpolation
