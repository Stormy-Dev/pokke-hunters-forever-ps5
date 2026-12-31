#include "flip_trace.hpp"
#include "mhf/psp/late_flips.hpp"
#include "vk_backend.hpp"

#include "flat_map.hpp"
#include "ge.hpp"
#include "fps_counter.hpp"
#include "hdr_color.hpp"
#include "hdr_effects.hpp"
#include "hd_text.hpp"
#include "hud_layout.hpp"
#include "entry_pool.hpp"
#include "fire.hpp"
#include "interpolation_replay.hpp"
#include "map_tiles.hpp"
#include "mapped_memory.hpp"
#include "shadow_planner.hpp"
#include "sharpness_blade.hpp"
#include "overlay/painter.hpp"
#include "mhf/psp/host_threads.hpp"
#include "smaa_shaders.hpp"
#include "test_action.hpp"
#include "texture_replacer.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <thread>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mhf::psp {

namespace vk {
#include "vk_shaders.inc"
} // namespace vk

namespace {

// GE registers used here (see platforms/psp/gpu/ge.cpp).
enum Reg : std::uint32_t {
    kVertexType = 0x12, kTextureMapEnable = 0x1E, kFogEnable = 0x1F, kAlphaBlendEnable = 0x21,
    kAlphaTestEnable = 0x22, kZTestEnable = 0x23, kStencilTestEnable = 0x24, kShadeMode = 0x50,
    kFramebufPtr = 0x9C, kFramebufWidth = 0x9D, kTexAddr0 = 0xA0, kTexBufWidth0 = 0xA8, kClutAddr = 0xB0,
    kClutAddrUpper = 0xB1, kTexSize0 = 0xB8, kTexMode = 0xC2, kTexFormat = 0xC3, kClutFormat = 0xC5,
    kTexFilter = 0xC6, kTexWrap = 0xC7, kTexFunc = 0xC9, kTexEnvColor = 0xCA, kFogColor = 0xCF,
    kFramebufPixFormat = 0xD2, kClearMode = 0xD3, kScissor1 = 0xD4, kScissor2 = 0xD5, kMinZ = 0xD6, kMaxZ = 0xD7,
    kAlphaTest = 0xDB, kZTest = 0xDE, kBlendMode = 0xDF, kBlendFixedA = 0xE0, kBlendFixedB = 0xE1,
    kZWriteDisable = 0xE7, kMaskRgb = 0xE8, kMaskAlpha = 0xE9, kViewportXScale = 0x42, kViewportYScale = 0x43,
    kViewportZScale = 0x44, kViewportXCenter = 0x45, kViewportYCenter = 0x46, kViewportZCenter = 0x47, kOffsetX = 0x4C,
    kOffsetY = 0x4D, kTexOffsetU = 0x4A, kTexOffsetV = 0x4B, kMaterialAlpha = 0x58,
};

// The registers that change how a primitive is drawn; a draw with the same values joins the batch before it.
constexpr std::array<std::uint32_t, 36> kStateRegs = {
    kVertexType, kTextureMapEnable, kFogEnable, kAlphaBlendEnable, kAlphaTestEnable, kZTestEnable,
    kStencilTestEnable, kShadeMode, kFramebufPtr, kFramebufWidth, kTexAddr0, kTexBufWidth0, kClutAddr,
    kClutAddrUpper, kTexSize0, kTexMode, kTexFormat, kClutFormat, kTexFilter, kTexWrap, kTexFunc, kTexEnvColor,
    kFogColor, kFramebufPixFormat, kClearMode, kScissor1, kScissor2, kMinZ, kMaxZ, kAlphaTest, kZTest, kBlendMode,
    kBlendFixedA, kBlendFixedB, kZWriteDisable, kMaskRgb,
};
using DrawKey = std::array<std::uint32_t, kStateRegs.size() + 2>;
std::uint32_t key_reg(const DrawKey &key, std::uint32_t reg); // the value of a state register in a key

constexpr int kFrames = 3; // command buffers in flight
constexpr float kFireReach = 3.2f; // how far a flame's light reaches, in heights of the game's picture of it
constexpr int kMostFire = fire::kGlow; // what the setting turns on

// Where the origin of a draw's model is from the eye.
std::array<float, 3> eye_of(const gpu::DrawInfo &draw) {
    const auto &w = draw.world, &v = draw.view;
    std::array<float, 3> out{};
    for (std::size_t k = 0; k < 3; ++k) out[k] = v[k] * w[9] + v[3 + k] * w[10] + v[6 + k] * w[11] + v[9 + k];
    return out;
}
constexpr VkDeviceSize kArenaChunk = 8u << 20u;
constexpr std::size_t kMaxTargets = 48;
constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
// The `shown` name of a cached texture drawn with its HD text page (the page's image is not the entry's own).
constexpr const char *kHdTextImage = "hd-text:";
// Sampler bits past the first three (linear 1, clamp s 2, clamp t 4): mip levels (pack images and HD text), blended
// between them, and the anisotropic filtering (1 to 16) from bit 8 on.
constexpr std::uint32_t kSamplerMips = 8, kSamplerMipBlend = 16, kSamplerAnisotropyShift = 8;

// The mip levels of a full chain down to 1x1.
std::uint32_t full_mip_chain(std::uint32_t w, std::uint32_t h) {
    std::uint32_t levels = 1;
    while ((std::max(w, h) >> levels) != 0) ++levels;
    return levels;
}

using GpuVertex = interpolation::ScreenVertex; // the vertex the shaders read (vk_shaders/draw.vert)
static_assert(sizeof(GpuVertex) == 36);
using interpolation::Camera;
using interpolation::kNoCamera;
using interpolation::Origin;
using interpolation::RawTriangle;

// Matches the push constants of vk_shaders/draw.*.
struct DrawConstants {
    float uv_xform[4];
    float target[2];
    float zrange[2];
    float env[4];
    float fog_color[4];
    std::int32_t tex[4];   // enable, function, rgba, doubled
    std::int32_t misc[4];  // clear, fog, zrange, alpha function
    std::int32_t alpha[4]; // reference, mask; what it covers for the shadows' mask
};
static_assert(sizeof(DrawConstants) == 112);

// What draw.frag is made for to draw with `k` (its kState): 0 anything; level 1: whether anything can be discarded; 2: all of it.
std::uint16_t shader_state(const DrawConstants &k, int level) {
    if (level == 0 || k.alpha[2] != 0) return 0;
    const bool clear = k.misc[0] != 0, keeps = clear || (k.misc[3] == 1 && k.misc[2] == 0);
    if (level == 1) return keeps ? 1 : 0;
    std::uint32_t state = 2u | (keeps ? 1u : 0u);
    if (clear) return static_cast<std::uint16_t>(state | 4u);
    if (k.misc[1] != 0) state |= 8u;
    if (k.misc[2] != 0) state |= 16u;
    if (k.tex[0] != 0) state |= 32u | (k.tex[2] != 0 ? 64u : 0u) | (k.tex[3] != 0 ? 128u : 0u) | (static_cast<std::uint32_t>(k.tex[1]) & 7u) << 8u;
    return static_cast<std::uint16_t>(state | (static_cast<std::uint32_t>(k.misc[3]) & 7u) << 11u);
}

// In a pipeline's shader state: draw_soft.frag (VulkanBackend::soften).
constexpr std::uint16_t kSoftShader = 1u << 14u;

// Matches the uniform block of vk_shaders/shadow.glsl (std140: vec4s and an ivec4).
struct ShadowUniforms {
    float center[4], right[4], up[4], dir[4], half_side[4], player_center[4];
    float proj[4], proj_z_vz[4], vp[4], size[4];
    float rc0[4], rc1[4], rc2[4], t[4];
    float f0[4], f1[4], f2[4], ft[4];
    float fog[4];
    std::int32_t ints[4];
    std::uint32_t tiles[32];
    std::int32_t figures[4];
    float figure[shadow::kMostFigures][4], figure_at[shadow::kMostFigures][4];
};
static_assert(sizeof(ShadowUniforms) == 752);

// Matches the push constants of vk_shaders/shadow_map.frag: one piece of a map.
struct ShadowPieceConstants {
    float uv_xform[4];
    std::int32_t alpha[4]; // function, reference, mask, clamp s
    std::int32_t other[4]; // clamp t, scenery
};
static_assert(sizeof(ShadowPieceConstants) == 48);

// Matches the push constants of vk_shaders/smaa.glsl (the picture's metrics: 1 / width, 1 / height, width, height) and
// vk_shaders/blur.* (uv_off, uv_scale, dir, dim).
struct PostConstants {
    float v[8];
};
static_assert(sizeof(PostConstants) == 32);

// Matches the push constants of vk_shaders/fire.glsl.
struct FireConstants {
    float target[2], depth[2], proj[4], vp[4], pixels[4];
};
static_assert(sizeof(FireConstants) == 64);

// Matches vk_shaders/fire.vert.
struct FireVertex {
    float pos[4], at[2], fire[4], centre[4];
};
static_assert(sizeof(FireVertex) == 56);

using interpolation::to_byte;

void unpack_rgb(std::uint32_t c, float out[4]) {
    out[0] = static_cast<float>(c & 0xFFu) / 255.0f;
    out[1] = static_cast<float>((c >> 8u) & 0xFFu) / 255.0f;
    out[2] = static_cast<float>((c >> 16u) & 0xFFu) / 255.0f;
    out[3] = 1.0f;
}

std::uint32_t expand(std::uint32_t v, int bits) {
    return bits == 4 ? v * 17u : bits == 5 ? (v << 3u) | (v >> 2u) : (v << 2u) | (v >> 4u);
}

// A framebuffer pixel (2 or 4 bytes, in the GE's format) as RGBA8.
std::uint32_t framebuffer_pixel(const std::uint8_t *p, std::uint32_t format) {
    if (format == 3) {
        std::uint32_t c;
        std::memcpy(&c, p, 4);
        return c;
    }
    std::uint16_t v;
    std::memcpy(&v, p, 2);
    std::uint32_t r, g, b, a;
    if (format == 0) { r = expand(v & 31u, 5); g = expand((v >> 5u) & 63u, 6); b = expand((v >> 11u) & 31u, 5); a = 255; }
    else if (format == 1) { r = expand(v & 31u, 5); g = expand((v >> 5u) & 31u, 5); b = expand((v >> 10u) & 31u, 5); a = (v & 0x8000u) ? 255u : 0u; }
    else { r = expand(v & 15u, 4); g = expand((v >> 4u) & 15u, 4); b = expand((v >> 8u) & 15u, 4); a = expand(v >> 12u, 4); }
    return r | (g << 8u) | (b << 16u) | (a << 24u);
}

// An RGBA8 pixel written in a framebuffer format (2 or 4 bytes).
void pack_pixel(const std::uint8_t *p, std::uint32_t format, std::uint8_t *out) {
    if (format == 3) {
        std::memcpy(out, p, 4);
        return;
    }
    std::uint16_t v;
    if (format == 0) v = static_cast<std::uint16_t>((p[0] >> 3) | ((p[1] >> 2) << 5) | ((p[2] >> 3) << 11));
    else if (format == 1) v = static_cast<std::uint16_t>((p[0] >> 3) | ((p[1] >> 3) << 5) | ((p[2] >> 3) << 10) | ((p[3] >> 7) << 15));
    else v = static_cast<std::uint16_t>((p[0] >> 4) | ((p[1] >> 4) << 4) | ((p[2] >> 4) << 8) | ((p[3] >> 4) << 12));
    std::memcpy(out, &v, 2);
}

// A row of RGBA8 pixels written in a framebuffer format: the format picked once, so that the loop is a plain one.
void pack_row(const std::uint8_t *in, std::uint32_t format, std::uint8_t *out, std::uint32_t width) {
    if (format == 3) {
        std::memcpy(out, in, static_cast<std::size_t>(width) * 4u);
        return;
    }
    const auto each = [&](auto pack) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint8_t *p = in + x * 4u;
            const auto v = static_cast<std::uint16_t>(pack(p[0], p[1], p[2], p[3]));
            std::memcpy(out + x * 2u, &v, 2);
        }
    };
    if (format == 0) each([](std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t) { return (r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11); });
    else if (format == 1) each([](std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a) { return (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | ((a >> 7) << 15); });
    else each([](std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a) { return (r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | ((a >> 4) << 12); });
}

VkBlendFactor blend_factor(std::uint32_t f, bool source_side, std::uint32_t fixed, bool &uses_constant) {
    switch (f) {
    case 0: return source_side ? VK_BLEND_FACTOR_DST_COLOR : VK_BLEND_FACTOR_SRC_COLOR;
    case 1: return source_side ? VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 2: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 3: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 4: return VK_BLEND_FACTOR_DST_ALPHA;
    case 5: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 6: return VK_BLEND_FACTOR_SRC_ALPHA;           // 2 * src alpha: approximated, as the OpenGL renderer does
    case 7: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA; // 1 - 2 * src alpha: approximated
    case 8: return VK_BLEND_FACTOR_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    default:
        if ((fixed & 0xFFFFFFu) == 0xFFFFFFu) return VK_BLEND_FACTOR_ONE;
        if ((fixed & 0xFFFFFFu) == 0) return VK_BLEND_FACTOR_ZERO;
        uses_constant = true;
        return VK_BLEND_FACTOR_CONSTANT_COLOR;
    }
}

// What a draw pipeline is made for; the rest is dynamic state or push constants.
struct PipelineKey {
    std::uint8_t blend{}, src{}, dst{}, op{}, write_mask{0xF}, depth_test{}, depth_compare{}, depth_write{}; // blend, depth_test, depth_write: 0 or 1
    std::uint16_t shader{}; // what draw.frag is made for (its kState; 0: anything, looked up as it draws)
    [[nodiscard]] std::uint64_t packed() const {
        return std::uint64_t{blend} | std::uint64_t{depth_test} << 1u | std::uint64_t{depth_write} << 2u |
               std::uint64_t{depth_compare} << 8u | std::uint64_t{src} << 16u | std::uint64_t{dst} << 24u | std::uint64_t{op} << 32u |
               std::uint64_t{write_mask} << 40u | std::uint64_t{shader} << 48u;
    }
};

using Clock = std::chrono::steady_clock;

// Debugging (MHF_VK_TIMES=1): where the drawing thread's time goes per picture shown, every 5 seconds: the waits for the
// GPU, the swapchain's acquire and present, the submits and the readbacks to guest RAM, each as time passed and as CPU
// time (a wait that spins shows as much CPU as time; one that sleeps, none).
std::uint64_t thread_cpu_ns() {
#if defined(CLOCK_THREAD_CPUTIME_ID)
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0) {
        return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000u + static_cast<std::uint64_t>(ts.tv_nsec);
    }
#endif
    return 0;
}

// The drawing thread's steps (MHF_VK_TIMES): waits on the GPU and the swapchain, then where its own work goes: the
// flip's interpolation bookkeeping and the in-between pictures, starting a frame (its wait on the GPU included) and new
// memory for vertices and uploads. The rest of the thread's time is the GE's and the batches'. Only steps that come a
// few times a picture: a clock read is a system call on some consoles, too slow for every batch.
enum TimedStep { kWaitGpu, kAcquire, kSubmit, kPresent, kReadback, kFlip, kBetween, kFrameStart, kArenaGrow, kTimedSteps };

struct StepTimes {
    static constexpr const char *kNames[kTimedSteps] = {"wait gpu", "acquire", "submit", "present", "readback", "flip", "in-between", "frame start", "new memory"};
    bool on = std::getenv("MHF_VK_TIMES") != nullptr;
    std::array<std::uint64_t, kTimedSteps> wall_ns{}, cpu_ns{};
    std::uint64_t pictures = 0, readbacks = 0, cpu_start = thread_cpu_ns();
    Clock::time_point start = Clock::now();

    void report() {
        ++pictures;
        const auto now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - start).count();
        if (!on || seconds < 5.0) return;
        const std::uint64_t cpu = thread_cpu_ns();
        const double per = 1e6 * static_cast<double>(pictures);
        std::string line;
        char part[96];
        for (int i = 0; i < kTimedSteps; ++i) {
            std::snprintf(part, sizeof part, ", %s %.2f (cpu %.2f)", kNames[i], static_cast<double>(wall_ns[i]) / per,
                          static_cast<double>(cpu_ns[i]) / per);
            line += part;
        }
        std::fprintf(stderr, "[vulkan] ms per picture (%.1f pictures/s, thread cpu %.2f)%s, readbacks %.2f\n",
                     static_cast<double>(pictures) / seconds, static_cast<double>(cpu - cpu_start) / per, line.c_str(),
                     static_cast<double>(readbacks) / static_cast<double>(pictures));
        *this = StepTimes{};
    }
};

// Times one step while alive (only with MHF_VK_TIMES).
class TimedScope {
public:
    TimedScope(StepTimes &times, TimedStep step) : times_(times), step_(step), on_(times.on) {
        if (tracing_ || late_) wall_ = Clock::now();
        if (on_) {
            wall_ = Clock::now();
            cpu_ = thread_cpu_ns();
        }
    }
    ~TimedScope() {
        if (tracing_ && Clock::now() - wall_ > std::chrono::milliseconds{1}) gpu::FlipTrace::get().mark(StepTimes::kNames[step_]);
        if (late_) {
            using Late = gpu::LateFlips;
            static constexpr Late::Step kLate[kTimedSteps] = {Late::kWaitGpu, Late::kAcquire, Late::kSubmit, Late::kPresent, Late::kReadback,
                                                              Late::kSteps, Late::kBetween, Late::kSteps, Late::kMemory};
            if (kLate[step_] != Late::kSteps) Late::add(kLate[step_], Clock::now() - wall_);
        }
        if (!on_) return;
        auto &t = times_;
        t.wall_ns[step_] += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - wall_).count());
        t.cpu_ns[step_] += thread_cpu_ns() - cpu_;
    }
    TimedScope(const TimedScope &) = delete;
    TimedScope &operator=(const TimedScope &) = delete;

private:
    StepTimes &times_;
    TimedStep step_;
    bool on_;
    const bool late_ = gpu::LateFlips::on();
    const bool tracing_ = gpu::FlipTrace::get().on(); // MHF_FLIP_TRACE: steps of more than a millisecond
    Clock::time_point wall_{};
    std::uint64_t cpu_ = 0;
};

// Debugging (MHF_VK_GPU_TIME=1): the GPU's time per picture shown, every 2 seconds. Each frame's commands are framed by
// two timestamps, read when the frame is done anyway (begin_frame), so nothing waits for them. A frame that starts
// while the one before is still running counts from that one's end: the figure is the time the GPU was busy. Split by
// what the frame showed: a flip's picture or an in-between one (a frame also carries what the game drew before it).
// Frames count when they are read, a few pictures late: a slow start can show above 100% busy for one report.
struct GpuTimes {
    bool on = false;
    double ns_per_tick = 1.0;
    std::uint64_t mask = ~0ull;
    std::uint64_t last_end = 0; // of the last frame read, in ticks (0: none)
    double busy_ns = 0, between_ns = 0, flip_ns = 0, slowest_ns = 0;
    std::uint64_t pictures = 0, between = 0, flips = 0;
    Clock::time_point start = Clock::now();

    // A frame's two timestamps; `kind`: 0 a frame not shown, 1 a flip's picture, 2 an in-between picture.
    // How long it took, in nanoseconds.
    double add(std::uint64_t begin, std::uint64_t end, int kind) {
        std::uint64_t ticks = (end - begin) & mask;
        if (last_end != 0) {
            const std::uint64_t overlap = (last_end - begin) & mask;
            if (overlap < ticks) ticks -= overlap;
        }
        last_end = end;
        const double ns = static_cast<double>(ticks) * ns_per_tick;
        busy_ns += ns;
        slowest_ns = std::max(slowest_ns, ns);
        if (kind == 1) {
            flip_ns += ns;
            ++flips;
        } else if (kind == 2) {
            between_ns += ns;
            ++between;
        }
        return ns;
    }

    void report() {
        ++pictures;
        const auto now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - start).count();
        if (seconds < 2.0) return;
        const auto ms = [](double ns, std::uint64_t n) { return n != 0 ? ns / 1e6 / static_cast<double>(n) : 0.0; };
        std::fprintf(stderr,
                     "[vulkan] gpu ms per picture %.2f (%.1f pictures/s, gpu busy %.0f%%), flip pictures %.2f, in-between %.2f, "
                     "slowest frame %.2f\n",
                     ms(busy_ns, pictures), static_cast<double>(pictures) / seconds, busy_ns / (seconds * 1e7),
                     ms(flip_ns, flips), ms(between_ns, between), slowest_ns / 1e6);
        busy_ns = between_ns = flip_ns = slowest_ns = 0;
        pictures = between = flips = 0;
        start = now;
    }
};

// Debugging (MHF_VK_GPU_STEPS=1, with MHF_VK_GPU_TIME): what that time goes into. A timestamp after each step; what passed
// since the one before is the step's. With other players on the same GPU their work in between counts too.
enum GpuStep { kGpuUpload, kGpuDrawing, kGpuStart, kGpuMapCopy, kGpuSceneryMap, kGpuMap, kGpuSmallMaps, kGpuMask, kGpuFactor, kGpuFactorOlder, kGpuFactorPlayer, kGpuFacing, kGpuAo, kGpuAoBlur, kGpuSoft, kGpuApply, kGpuSmaaCopy, kGpuSmaaEdges, kGpuSmaaWeights, kGpuSmaa, kGpuFire, kGpuGlow, kGpuPresent, kGpuSteps };
struct GpuStepTimes {
    static constexpr std::uint32_t kMarks = 256; // a frame's timestamps
    struct Frame {
        std::uint8_t step[kMarks]{};
        std::uint32_t count{};
    };
    bool on = false;
    double ns[kGpuSteps]{};
    std::uint64_t pictures = 0;
    Clock::time_point start = Clock::now();

    // `turn` >= 0: MHF_VK_LAB's, told whatever the time.
    void report(int turn = -1) {
        if (turn < 0) ++pictures;
        const auto now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - start).count();
        if ((turn < 0 && seconds < 4.0) || pictures == 0) return;
        static constexpr const char *kNames[kGpuSteps] = {"uploads", "drawing", "start", "map copy", "scenery map", "map", "small maps", "mask", "factor", "factor older", "factor player", "facing", "ao", "ao blur", "soft", "apply", "smaa copy", "smaa edges", "smaa weights", "smaa blend", "fire", "glow", "present"};
        std::string line;
        char part[64];
        for (int i = 0; i < kGpuSteps; ++i) {
            std::snprintf(part, sizeof part, "%s %s %.3f", i != 0 ? "," : "", kNames[i], ns[i] / 1e6 / static_cast<double>(pictures));
            line += part;
        }
        if (turn >= 0) std::fprintf(stderr, "[lab] variant %d ", turn);
        std::fprintf(stderr, "[vulkan] gpu steps, ms per picture (%.0f pictures/s):%s\n", static_cast<double>(pictures) / seconds, line.c_str());
        std::fill(ns, ns + kGpuSteps, 0.0);
        pictures = 0;
        start = now;
    }
};

// The descriptor sets of one frame by image view and sampler: open addressing in a table kept from frame to frame, so
// that looking one up is a hash and a compare or two, and a frame allocates nothing once the table is big enough.
// Emptied each frame in constant time (each slot carries the round it was filled in).
class DescriptorTable {
public:
    // The set of `view` with `sampler` this frame, or VK_NULL_HANDLE.
    [[nodiscard]] VkDescriptorSet find(VkImageView view, VkSampler sampler) const {
        if (slots_.empty()) return VK_NULL_HANDLE;
        const Slot &slot = slots_[at(view, sampler)];
        return slot.round == round_ ? slot.set : VK_NULL_HANDLE;
    }
    void add(VkImageView view, VkSampler sampler, VkDescriptorSet set) {
        if ((count_ + 1) * 2 > slots_.size()) grow();
        Slot &slot = slots_[at(view, sampler)];
        if (slot.round != round_) ++count_;
        slot = {view, sampler, set, round_};
    }
    // Forgets the sets of `view` (its image is going away; the handle may come again for another one).
    void forget(VkImageView view) {
        for (Slot &slot : slots_) {
            if (slot.round == round_ && slot.view == view) slot.set = VK_NULL_HANDLE; // kept: the slots after it stay found
        }
    }
    void clear() {
        count_ = 0;
        if (++round_ == 0) { // the rounds wrapped: forget the old marks
            for (Slot &slot : slots_) slot.round = 0;
            round_ = 1;
        }
    }

private:
    struct Slot {
        VkImageView view{};
        VkSampler sampler{};
        VkDescriptorSet set{};
        std::uint32_t round{};
    };
    // The slot of the key this round, or the empty one where it goes.
    [[nodiscard]] std::size_t at(VkImageView view, VkSampler sampler) const {
        const std::uint64_t key = reinterpret_cast<std::uint64_t>(view) ^ (reinterpret_cast<std::uint64_t>(sampler) * 0xC2B2AE3D27D4EB4Full);
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 32u) & mask;
        while (slots_[i].round == round_ && !(slots_[i].view == view && slots_[i].sampler == sampler)) i = (i + 1) & mask;
        return i;
    }
    void grow() {
        std::vector<Slot> old(std::max<std::size_t>(256, slots_.size() * 2));
        old.swap(slots_);
        const std::uint32_t was = round_;
        round_ = 1;
        count_ = 0;
        for (const Slot &slot : old) {
            if (slot.round == was) add(slot.view, slot.sampler, slot.set);
        }
    }
    std::vector<Slot> slots_;
    std::size_t count_{};
    std::uint32_t round_{1};
};

class VulkanBackend final : public gpu::Backend {
public:
    VulkanBackend(vk::Context &context, vk::PictureTarget *target, int scale, psprecomp::GuestMemory &memory,
                  TextureFilter filter, OverlayImage *overlay, LiveSettings *live, int factor)
        : c_(&context), target_(target), api_(c_->api), dev_(c_->device), memory_(memory),
          scale_(std::clamp(scale, 1, 10)), overlay_(overlay), live_(live != nullptr ? live : &own_live_),
          factor_(std::clamp(factor, 1, 6)), interpolate_(factor_ > 1) {
        if (live == nullptr) own_live_.texture_filter.store(filter);
        replay_.world_scale = live_->world_scale;
        replacer_ = std::make_unique<textures::Replacer>(live_->texture_pack_folder, live_->texture_pack_game,
                                                         live_->builtin_textures_folder, live_->other_texture_packs);
        pack_budget_ = replacer_->budget();
        hd_text_ = std::make_unique<HdText>(memory_, live_->builtin_textures_folder, replacer_->log());
        shadow_ = std::make_unique<shadow::Planner>(*live_);
    }
    ~VulkanBackend() override;

    bool init();

    void triangle(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c) override {
        if (shadow_->hidden_round_shadow(ge, a, b, c)) return;
        prepare(ge);
        if (!through_ && !(a.has_world && b.has_world && c.has_world)) raw_incomplete(); // a 3D line, say
        const bool flat = (ge.reg(kShadeMode) & 1u) == 0;
        push(a, flat ? &c : nullptr);
        push(b, flat ? &c : nullptr);
        push(c, nullptr);
        setup_.largest_draw = std::max(setup_.largest_draw, ++draw_triangles_);
        if (needs_origins()) {
            const std::uint16_t camera = a.has_world && b.has_world && c.has_world ? camera_for(ge) : kNoCamera;
            record(a, a, camera, false);
            record(b, b, camera, false);
            record(c, c, camera, false);
        }
    }

    [[nodiscard]] gpu::GuardBand guard_band() const override { return gpu::guard_band_for(hud_.stretch(), true); }

    void draw_started(const gpu::DrawInfo &draw) override {
        if (!draw.same_state) ++draw_serial_; // the GE's state can only have changed since the last draw
        if (draw.layer != draw_layer_) draw_batch(); // a batch holds draws of one layer (HudLayout places 2D by it)
        draw_layer_ = draw.layer;
        if (!draw.same_state && !draw.through) {
            const auto &q = draw.projection;
            const auto &vp = draw.viewport;
            draw_depth_ = {};
            if (q[11] != 0.0f && q[15] == 0.0f) draw_depth_ = {vp[2] * q[14], vp[2] * q[10] / q[11] + vp[5], std::fabs(vp[1] * q[5])};
        }
        if (fire_level_ != fire::kOriginal && !draw.same_state && !draw.through) { // nor two fires
            const std::array<float, 3> eye = eye_of(draw);
            if (setup_.fire.kind != fire::Kind::None && eye != draw_eye_) draw_batch();
            draw_eye_ = eye;
            const auto &q = draw.projection;
            const auto &vp = draw.viewport;
            draw_view_ = {{q[0], q[5], q[10], q[11], q[14], q[15]}, {vp[0], vp[1], vp[2]}, {vp[3] - vp[6], vp[4] - vp[7], vp[5]}};
        }
        // Nor does a batch mix what hangs on the camera with the scene, or two such sheets (HudLayout::note_3d).
        hud_.begin_draw({draw.world, draw.view, draw.vertex_address, draw.index_address != 0, draw.through, draw.same_state},
                        live_->world_scale, [this] { draw_batch(); });
        draw_triangles_ = 0;
        shadow_->begin_draw(draw, frame_);
        if (!interpolate_) return;
        DrawUses &uses = draw_uses_[draw.vertex_address + std::uint64_t{1}];
        if (uses.frame != frame_) uses = {frame_, 0};
        draw_use_ = ++uses.count;
        replay_.record_draw(draw);
    }

    // triangle_unclipped and triangle for a whole command: each vertex made ready once, the state looked at once.
    bool triangles(gpu::Ge &ge, const gpu::Vertex *vertices, const gpu::ScreenPoint *points, const std::uint32_t *corners, std::size_t count) override {
        if (interpolate_) {
            if (!replay_.enabled || replay_.recording.empty()) return false;
            prepare(ge);
            if (needs_origins()) return false;
        }
        const bool flat = (ge.reg(kShadeMode) & 1u) == 0;
        const bool round_shadows = shadow_->hides_round_shadows();
        const auto draw = static_cast<std::uint32_t>(interpolate_ ? replay_.recording.size() - 1 : 0);
        const auto screen = [](const gpu::Vertex &v, const gpu::ScreenPoint &p, const gpu::ScreenPoint &paint) {
            GpuVertex g;
            g.x = p.x;
            g.y = p.y;
            g.z = p.z;
            g.inv_w = p.inv_w > 0.0f ? p.inv_w : 1.0f;
            g.u = v.u;
            g.v = v.v;
            std::memcpy(g.color, &paint.color, 4);
            std::memcpy(g.spec, &paint.specular, 4);
            g.fog = v.fog;
            return g;
        };
        const auto raw = [scale = replay_.world_scale](const gpu::Vertex &v, const gpu::ScreenPoint &paint) {
            interpolation::RawVertex r;
            for (int k = 0; k < 3; ++k) r.world[k] = v.world[k] * scale;
            r.u = v.u;
            r.v = v.v;
            std::memcpy(r.color, &paint.color, 4);
            std::memcpy(r.spec, &paint.specular, 4);
            r.fog = v.fog;
            return r;
        };
        interpolation::DrawSummary none;
        interpolation::WorldPoints where(interpolate_ ? replay_.recording.back() : none);
        for (std::size_t k = 0; k < count; ++k, corners += 3) {
            const std::uint32_t i[3] = {corners[0], corners[1], corners[2]};
            const gpu::Vertex &a = vertices[i[0]], &b = vertices[i[1]], &c = vertices[i[2]];
            if (round_shadows && shadow_->hidden_round_shadow(ge, a, b, c)) continue;
            if (shadow_->capturing()) capture(ge, a, b, c);
            const gpu::ScreenPoint &last = points[i[2]]; // flat shading: the last vertex's colours
            if (interpolate_) {
                RawTriangle &t = raw_batch_.emplace_back();
                for (int j = 0; j < 3; ++j) t.v[j] = raw(vertices[i[j]], flat ? last : points[i[j]]);
                t.draw = draw;
                for (const interpolation::RawVertex &v : t.v) where.add(v.world);
            }
            const auto place = points[i[0]].place | points[i[1]].place | points[i[2]].place;
            if (place != gpu::ScreenPoint::Held) {
                if ((place & gpu::ScreenPoint::Outside) == 0) ge.clip_triangle(a, b, c);
                else ge.left_out(a, b, c);
                continue;
            }
            prepare(ge);
            if (batch_.empty()) batch_layer_ = draw_layer_, batch_depth_ = draw_depth_;
            const std::size_t at = batch_.size();
            batch_.resize(at + 3u);
            for (std::size_t j = 0; j < 3; ++j) batch_[at + j] = screen(vertices[i[j]], points[i[j]], flat ? last : points[i[j]]);
            setup_.largest_draw = std::max(setup_.largest_draw, ++draw_triangles_);
        }
        where.done();
        return true;
    }

    void triangle_unclipped(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c) override {
        if (shadow_->hidden_round_shadow(ge, a, b, c)) return;
        if (shadow_->capturing()) capture(ge, a, b, c);
        if (!interpolate_ || !replay_.enabled || replay_.recording.empty()) return;
        prepare(ge);
        if (!a.has_world || !b.has_world || !c.has_world) {
            raw_incomplete();
            return;
        }
        const bool flat = (ge.reg(kShadeMode) & 1u) == 0;
        raw_batch_.push_back(interpolation::raw_triangle(a, b, c, flat, static_cast<std::uint32_t>(replay_.recording.size() - 1),
                                                         replay_.recording.back(), replay_.world_scale));
    }

    void sprite(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b) override {
        prepare(ge);
        if (!through_) raw_incomplete(); // a 3D sprite: interpolation v2 cannot make this batch again
        gpu::Vertex tl = b, tr = b, bl = b, br = b;
        tl.x = a.x; tl.y = a.y; tl.u = a.u; tl.v = a.v;
        tr.x = b.x; tr.y = a.y; tr.u = b.u; tr.v = a.v;
        bl.x = a.x; bl.y = b.y; bl.u = a.u; bl.v = b.v;
        // A 2D sprite whose second corner is up and right (or down and left) of its first shows its texture turned a
        // quarter (as the PSP draws it, issue #77): the other two corners swap their texture coordinates.
        if (through_ && ((a.x < b.x && a.y > b.y) || (a.x > b.x && a.y < b.y))) {
            std::swap(tr.u, bl.u);
            std::swap(tr.v, bl.v);
        }
        for (gpu::Vertex *v : {&tl, &tr, &bl, &br}) v->w = 1.0f;
        push(tl, nullptr);
        push(tr, nullptr);
        push(bl, nullptr);
        push(tr, nullptr);
        push(br, nullptr);
        push(bl, nullptr);
        if (needs_origins()) {
            const std::uint16_t camera = a.has_world && b.has_world ? camera_for(ge) : kNoCamera;
            record(a, a, camera, true); // top left: x and y from a
            record(b, a, camera, true); // top right
            record(a, b, camera, true); // bottom left
            record(b, a, camera, true);
            record(b, b, camera, true); // bottom right
            record(a, b, camera, true);
        }
    }

    void block_transfer(std::uint32_t src, std::uint32_t src_stride, std::uint32_t sx, std::uint32_t sy, std::uint32_t dst,
                        std::uint32_t dst_stride, std::uint32_t dx, std::uint32_t dy, std::uint32_t width,
                        std::uint32_t height, std::uint32_t bpp) override;
    void flush() override;
    void present(std::uint32_t address, std::uint32_t stride, std::uint32_t pixel_format) override;

    // Frame interpolation: the next in-between picture is due then (the GE worker calls tick() when it has no list).
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> next_wakeup() const override {
        if (pacing_.active) return pacing_.next_due;
        if (overlay_ != nullptr && !failed_) { // the menu is up: redraw it every refresh, even when the game shows nothing new
            std::lock_guard lock(overlay_->mutex);
            if (overlay_->continuous) return last_show_ + std::chrono::milliseconds(16);
        }
        return std::nullopt;
    }
    void tick() override;
    void waited(std::chrono::steady_clock::duration) override {}
    [[nodiscard]] std::chrono::steady_clock::duration tick_time() const override { return mid_list_time_; }

private:
    // ---- memory
    struct Buffer {
        VkBuffer buffer{};
        VkDeviceMemory memory{};
        std::uint8_t *mapped{};
        VkDeviceSize size{};
    };
    struct Image {
        VkImage image{};
        VkDeviceMemory memory{};
        VkImageView view{};
        std::uint32_t width{}, height{};
        VkFormat format{};
        std::uint32_t levels{1};
    };
    struct Slice {
        VkBuffer buffer{};
        VkDeviceSize offset{};
        std::uint8_t *data{};
    };
    // Host-visible memory for one frame's vertices, uploads and readbacks, recycled when the frame is done.
    struct Arena {
        std::vector<Buffer> chunks;
        std::size_t chunk{};
        VkDeviceSize used{};
        VkDeviceSize total{};
        std::uint32_t idle_frames{}; // frames in a row that needed a chunk less than the arena has
    };
    struct Frame {
        VkCommandPool pool{};
        VkCommandBuffer upload{}, main{};
        VkFence fence{};
        VkSemaphore acquired{};
        bool submitted{};
        std::uint64_t serial{};
        bool timing{}; // its start was written
        int timed{}; // its timestamps were written (MHF_VK_GPU_TIME): 1 + GpuTimes::add's kind
        Arena arena;
        std::vector<VkDescriptorPool> descriptor_pools;
        std::size_t descriptor_pool{};
        std::vector<std::function<void()>> garbage; // run once the frame's work is done
    };
    struct Target {
        std::uint32_t address{}, stride{}, width{}, height{}, format{};
        Image color, depth;
        VkFramebuffer framebuffer{};
        VkFramebuffer color_only{}; // its colour alone (projected shadows multiply into it while reading its depth)
        std::uint64_t last_draw{}, last_use{}, copied{};
        // For an HDR display: how much each part of the picture glows (r: 0 to 1), made with its first flame. `glowing` tells one
        // picture's from another's; 0: nothing glows.
        Image glow;
        VkFramebuffer glow_fb{};
        std::uint64_t glowing{};
        bool glow_unmade{}; // it still holds an older picture's: cleared by the first pass into it
        [[nodiscard]] std::uint32_t bytes_per_pixel() const { return format == 3 ? 4u : 2u; }
        [[nodiscard]] std::uint32_t end() const { return address + stride * height * bytes_per_pixel(); }
    };
    struct CachedTexture {
        Image image;      // its own: the game's texture (none while a pack image or an HD page is drawn instead)
        VkImageView view{}; // what is drawn: its own, a pack image's or an HD page's
        std::uint64_t hash{};
        std::uint64_t checked_frame{~0ull};
        std::uint64_t checked_clut{~0ull};
        std::uint64_t last_use{};
        // Texture packs (as the OpenGL renderer's): the image drawn instead of the game's (`shown`: its view is then
        // pack_images_'s), the one being decoded for it (its name and files, and the loader generation last looked at),
        // the part of the texture it covers, its [filtering], and the lowest row drawn in through mode (512-tall textures
        // are hashed down to it).
        bool mips{};
        std::uint8_t filter{};
        float uv_scale[2]{1.0f, 1.0f};
        std::string pending, shown;
        std::vector<std::filesystem::path> pending_files;
        std::uint64_t pending_generation{~0ull};
        std::uint16_t max_seen_v{}, keyed_max_v{};
        // Projected shadows (shadow::Planner): the game's texture as the OpenGL renderer hashes it (Ge::texture_hash,
        // which the shadows' lists go by), the share of its texels clearly transparent and its zone (< 0: not known yet).
        std::uint64_t shadow_hash{};
        float holes{-1.0f};
        int zone{-1};
        Backdrop backdrop{}; // one of the game's pictures that may fill a wider view
        fire::Kind fire{}; // what of a fire it shows (once fire_known)
        bool fire_known{};
    };
    // How the depth tells the distance from the eye: scale / (depth - far); and how many PSP pixels one unit is at distance 1.
    struct DepthLine {
        float scale{}, far_end{}, pixels{};
    };
    struct Setup {
        Target *target{};
        std::uint32_t target_address{}; // VRAM offset of the target (a recorded batch outlives the pointer)
        DrawKey key{};
        VkImageView texture{};
        bool textured{};
        bool through{};
        bool self_sampled{}; // the texture is a copy of the target being drawn: it cannot be replayed later
        std::uint32_t sampled_target{}; // VRAM offset + 1 of the render target it reads as its texture (0: none)
        PipelineKey pipeline;
        float blend_constant[4]{};
        VkRect2D scissor{};
        DrawConstants constants{};
        std::uint32_t sampler{}; // samplers' bits (sampler_for)
        // The texture is a pack image or an HD text page (mip levels), its pack [filtering], and whether it is HD text
        // (resolve_texture_sampling).
        bool mips{}, hd_text{};
        std::uint8_t pack_filter{};
        // For the HUD size and widescreen (HudLayout): the GE's scissor (left, top, right and bottom, inclusive, within
        // the target), what the texture is, and what tells a 3D overlay or a figure.
        std::uint32_t scissor_box[4]{};
        bool game_linear{};
        float tex_width{1}, tex_height{1};
        Backdrop backdrop{};
        bool clear{}, overlay{}, see_through{}, skinned{};
        // A weather overlay of a wider picture: widened this much around x 240 when drawn (its vertices are kept as
        // placed, for the in-between pictures); 1: not at all.
        float widen{1};
        // For projected shadows (shadow::Batch): the texture's hash (CachedTexture::shadow_hash; 0: none), the batch's
        // layer, the triangles of its largest draw, and what the shadows' lists and rules say of it.
        std::uint64_t tex_hash{};
        std::uint32_t layer{gpu::DrawInfo::kNoLayer};
        std::uint32_t largest_draw{};
        bool moving{true}, haze{}, listed{};
        DepthLine depth_line{};
        bool soft{}; // drawn by draw_soft.frag (soften)
        fire::Shown fire{}; // the fire it is part of (fire.hpp)
        bool glows{};       // light an HDR display shows brighter than white (hdr_effects.hpp)
    };
    // Frame interpolation: one batch of primitives as it was drawn, kept to draw it again between two flips.
    struct TapeEntry {
        Setup setup;
        std::vector<GpuVertex> vertices;
        std::vector<Origin> origins;        // one per vertex (the first design)
        std::vector<RawTriangle> raw;       // the second design: the batch's 3D triangles before clipping
        bool raw_complete = true;           // every primitive of the batch is among them
        shadow::MaskUse mask;               // how it went into the shadows' mask
    };
    // An effect of the batch as interpolation::Replay fades it between two flips, and its state.
    static void tell_fade(const TapeEntry &entry, interpolation::BatchView &view);

    bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host, Buffer &out);
    void destroy_buffer(Buffer &b);
    bool create_image(std::uint32_t w, std::uint32_t h, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                      Image &out, std::uint32_t levels = 1);
    void destroy_image(Image &image);
    void discard_image(Image &image); // destroyed once the GPU is done with it
    Slice allocate(VkDeviceSize size, VkDeviceSize align = 16);

    bool create_pipelines();
    VkPipeline pipeline_for(const PipelineKey &key);
    // `mask`: 0 the draw as the GE has it; 1 or 2 its copy into the shadows' mask, by alpha into r or by light into g (mask_pipeline);
    // 3 what it hides of the glow behind it, 4 how much it glows itself (cover_glow).
    VkPipeline make_pipeline(const PipelineKey &key, int mask = 0);
    VkDescriptorSet descriptor_for(VkImageView view, VkSampler sampler);

    bool begin_frame();
    bool submit(bool wait, bool presenting = false, std::uint32_t image_index = 0);
    void barrier(VkCommandBuffer cmd);
    void initialize_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect);
    void end_pass();
    void begin_pass(Target &target, bool soft = false);
    float particle_size(const Setup &setup, std::span<const GpuVertex> vertices) const;
    bool soften(Setup &setup, std::span<const GpuVertex> vertices);
    float lens_fade(const Setup &setup, std::span<const GpuVertex> vertices) const;

    Target &target_for(std::uint32_t address, std::uint32_t stride, std::uint32_t format, std::uint32_t needed_height);
    bool allocate_target(Target &rt, std::uint32_t height);
    void destroy_target(Target &rt);
    Target *find_target(std::uint32_t vram_offset, bool drawn_only);
    VkImageView texture_for(const gpu::Ge &ge, float uv_xform[4]);
    bool upload_game_texture(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, CachedTexture &t, bool &decoded);
    const Image *copy_of(Target &rt);
    VkSampler sampler_for(std::uint32_t bits);
    [[nodiscard]] std::uint32_t sampler_bits(const TextureSampling &sampling, bool clamp_s, bool clamp_t, bool mips) const;

    // Texture packs and HD text (texture_replacer.hpp, hd_text.hpp), as the OpenGL renderer draws them: the image for
    // the current texture, putting a decoded image on the GPU (with the mip levels made here when it has none and
    // they are wanted), drawing a page of text again where it changed, and keeping pack images within their budget.
    void look_up_pack(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, CachedTexture &t);
    bool upload_pack_image(CachedTexture &t, const std::string &name, const textures::Image &image);
    void use_pack_image(CachedTexture &t, const std::string &name);
    void release_texture(CachedTexture &t);
    void drop_textures();
    void trim_pack_memory();
    VkImageView draw_hd_text(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info);
    // Mip levels 1 on of `image` made again from level 0 where `x, y, w, h` (its pixels) changed.
    void make_mips(VkCommandBuffer cmd, const Image &image, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h);
    // `bytes` of host memory to copy from, for this frame's commands: from the arena, or a buffer of its own for a big
    // image (freed once the frame is done, so the arena does not keep it).
    Slice staging(VkDeviceSize bytes);

    void prepare(const gpu::Ge &ge);
    void note_fire(const gpu::Ge &ge);
    void lead_fire(const fire::Shown &shown, float t, GpuVertex *vertices, std::size_t count);
    void choose_fire();
    bool fire_setup();
    bool make_color_pass();
    [[nodiscard]] bool gather_flame(const Setup &setup, float t, std::span<const GpuVertex> vertices);
    void draw_flames(Target &rt, const fire::View &view);
    // The glow of what an HDR display shows brighter than white (Context::hdr), in a picture of its own beside the target's.
    bool glow_setup();
    bool glow_target(Target &rt);
    void begin_glow(Target &rt, bool first);
    void cover_later(const Setup &setup, Target &rt, const Slice &vertices, std::uint32_t count, VkDescriptorSet texture);
    void cover_glow();
    void tell_glow();
    void drop_glow(Target &rt);
    void draw_candles(const Setup &setup, Target &rt, float t, std::span<const GpuVertex> vertices);
    void apply_state(const gpu::Ge &ge);
    void push(const gpu::Vertex &v, const gpu::Vertex *color_from);
    void draw_batch();
    const Setup &place_batch();
    void draw_vertices(const Setup &setup, Target &rt, const Slice &vertices, std::uint32_t count);

    // ---- frame interpolation (docs/05-runtime-hle.md §6, interpolation_replay.hpp)
    std::uint16_t camera_for(const gpu::Ge &ge);
    void record(const gpu::Vertex &x_from, const gpu::Vertex &y_from, std::uint16_t camera, bool sprite) {
        batch_origins_.push_back(interpolation::origin_of(x_from, y_from, camera, sprite, draw_use_));
    }
    // Where each recorded vertex came from (Origin) is for the first design's placing again: with the second, only the
    // 2D batches and the 3D ones it cannot make again need it.
    [[nodiscard]] bool needs_origins() const { return interpolate_ && (!replay_.enabled || through_ || !raw_complete_); }
    // A 3D triangle for the shadows (Planner::capture).
    void capture(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c) {
        shadow_->capture(ge, a, b, c, [&] {
            prepare(ge);
            shadow::DrawFacts facts;
            facts.texture = reinterpret_cast<std::uint64_t>(setup_.texture);
            std::copy(setup_.constants.uv_xform, setup_.constants.uv_xform + 4, facts.xform);
            facts.target = setup_.target_address;
            facts.texture_hash = shadow_texture_hash_;
            facts.holes = shadow_texture_holes_;
            facts.zone = shadow_texture_zone_;
            return facts;
        });
    }
    void raw_incomplete() {
        if (!raw_complete_) return;
        raw_complete_ = false;
        if (interpolate_ && replay_.enabled) batch_origins_.resize(batch_.size()); // drawn where they were recorded
    }
    bool present_interpolated(Target &shown, const float uv_max[2]);
    void ensure_slot(Image &slot, std::uint32_t w, std::uint32_t h);
    bool render_between(float t);
    bool clears_all(const std::vector<TapeEntry> &batches, std::uint32_t width, std::uint32_t height);
    bool clears_depth_{}; // and the depth with it
    bool clears_all_{}; // the last picture's answer (MHF_VK_GPU_STEPS tells each change)
    void show_between(float phase);
    void show_final();
    void plan_log(float phase) const;
    [[nodiscard]] std::chrono::steady_clock::time_point meant(float phase) const;
    void flush_pictures();
    void retire_old_images();
    void apply_live_fps();

    void upload_rect(Target &rt, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h);
    void copy_to_ram(Target &from, std::uint32_t src, std::uint32_t sx, std::uint32_t sy, std::uint32_t dst,
                     std::uint32_t dst_stride, std::uint32_t dx, std::uint32_t dy, std::uint32_t width, std::uint32_t height);
    void copy_shown_to_vram(Target *shown);
    // `glow`: how much each part of it glows (Target::glow).
    void show(const Image *picture, float uv_max_x, float uv_max_y, float aspect, const Image *glow = nullptr);
    void dump(const Image &picture, std::uint32_t w, std::uint32_t h);
    void read_back();
    void finish_flip();
    void apply_live_scale();
    bool scale_fits(int scale);
    void set_scale(int scale);

    // ---- post-processing (docs/05-runtime-hle.md §6): SMAA on the 3D of a picture before the 2D over it, and the
    // in-game menu's blurred background, as the OpenGL renderer does them. Made on first use
    // (SMAA with the renderer where it is on).
    [[nodiscard]] static bool screen_sized(const Target &rt) {
        return rt.width >= 480u && rt.width <= 512u && rt.height >= 272u && rt.height <= 274u;
    }
    VkShaderModule shader_module(const std::uint32_t *code, std::size_t bytes);
    bool ensure_post();
    VkPipeline make_post_pipeline(VkShaderModule vs, VkShaderModule fs, VkRenderPass pass);
    VkPipeline make_compute_pipeline(VkShaderModule shader, VkPipelineLayout layout);
    bool make_post_framebuffer(const Image &image, VkFramebuffer &out);
    void drop_framebuffer(VkFramebuffer &fb);
    void post_draw(VkRenderPass pass, VkFramebuffer framebuffer, VkExtent2D area, VkPipeline pipeline,
                   const VkDescriptorSet *sets, std::uint32_t count, const PostConstants &constants);
    bool ensure_smaa(std::uint32_t w, std::uint32_t h);
    bool smaa_setup();
    bool smaa_fail(const char *what);
    void drop_smaa_targets();
    void apply_smaa(Target &rt);
    const Image *blur(const Image &picture, float uv_max_x, float uv_max_y, float aspect, VkExtent2D window);
    const Image *sides(const Image &picture, float uv_max_x, float uv_max_y, float aspect, VkExtent2D window);

    // ---- projected shadows (enhancement, off by default; LiveSettings::shadow): shadow::Planner works out what casts and
    // where the sun is, as for the OpenGL renderer; drawn here as there, once a flip, after the 3D and before the 2D.
    struct ShadowMap {
        Image kind, depth; // whether the scenery casts there (its shadows' edges are softer), and the depth from the sun
        VkFramebuffer framebuffer{};
        std::uint64_t scenery{};  // which drawing of the kept scenery (shadow_scenery_) lies in it; 0: none, or not all of it
        shadow::MapTiles drawn;   // and where it was drawn over since
    };
    std::uint64_t shadow_scenery_{1}; // counts the drawings of shadow_seen_
    std::vector<shadow::MapTiles::Rect> map_rects_;
    std::vector<VkImageCopy> map_copies_;
    void compare_factors(Buffer pictures, VkDeviceSize bytes);
    void check_copy(const ShadowMap &map, std::uint32_t size);
    void mark_drawn(const shadow::Pass &p, const shadow::Kept &kept, shadow::MapTiles &out) const;
    bool shadow_setup();
    bool shadow_pipelines();
    bool make_shadow_map(std::uint32_t size, ShadowMap &out);
    bool make_shadow_maps();
    void drop_shadow_map(ShadowMap &map);
    VkPipeline make_shadow_pipeline(VkShaderModule vs, VkShaderModule fs, VkRenderPass pass, int vertices, int blend);
    VkPipeline mask_pipeline(const PipelineKey &key, bool lifted);
    bool shadow_uniforms(const ShadowUniforms &u, VkDescriptorSet &set, std::uint32_t &offset);
    VkFramebuffer color_framebuffer(Target &rt);
    [[nodiscard]] shadow::Batch shadow_batch(const Setup &setup) const;
    void run_shadow(Target &rt);
    void draw_shadow_map(const shadow::Pass &p, shadow::MapGeometry &geometry, ShadowMap *into = nullptr, bool moving_only = false);
    void draw_small_maps(const shadow::Pass &p, shadow::MapGeometry &geometry);
    void draw_map_pieces(std::span<const shadow::KeptRange> pieces);
    bool upload_map_geometry(shadow::MapGeometry &geometry);
    void ask_for_figures();
    // `proj`: the scene's projection (shadow::Pass::proj's elements) the picture was drawn with, when not the flip's.
    // `older`: an in-between picture's flip before (its map, and `older_eye_to_map`), mixed with `p`'s by `share` of p.
    void apply_shadow(Target &rt, const shadow::Pass &p, const float *eye_to_map, const float *proj = nullptr,
                      const shadow::Pass *older = nullptr, const float *older_eye_to_map = nullptr, float share = 1.0f);
    void shadow_mask_effect(const Setup &setup, Target &rt, const Slice &vertices, std::uint32_t count, const shadow::MaskUse &use,
                            const Setup &shown, bool between = false); // `shown`: as the picture has it (soften)
    void draw_masks();
    bool begin_mask(Target &rt, std::uint64_t frame, bool between);
    void drop_masks(const Target &rt);
    bool between_mask_{}; // this in-between picture has begun a mask of its own, over its flip's

    vk::Context *c_;
    vk::PictureTarget *target_; // the window or a picture of its own (split screen); nullptr: nothing is shown (tests)
    const vk::Api &api_;
    VkDevice dev_;
    psprecomp::GuestMemory &memory_;
    int scale_;
    OverlayImage *overlay_;
    LiveSettings own_live_;
    LiveSettings *live_;

    VkFormat depth_format_{};
    VkRenderPass target_pass_{};
    VkDescriptorSetLayout set_layout_{};
    VkPipelineLayout draw_layout_{};
    VkPipelineLayout draw_soft_layout_{}; // the same, with the depth as a second set
    VkShaderModule draw_vs_{}, draw_fs_{}, draw_soft_fs_{}, draw_mask_fs_{};
    std::unordered_map<std::uint64_t, VkPipeline> pipelines_;
    std::array<VkSampler, 8> samplers_{}; // linear 1, clamp s 2, clamp t 4
    std::unordered_map<std::uint32_t, VkSampler> mip_samplers_; // with mip levels (kSamplerMips), made when first used
    float anisotropy_ = 1.0f;             // the most the device offers (1: none)
    std::array<Frame, kFrames> frames_{};
    int current_frame_{};
    std::uint64_t serial_{};
    bool recording_{};
    bool failed_{};
    bool failed_logged_{};
    // The last picture shown, for the menu drawn again over it (redraw_menu): its view, the part shown and its shape.
    std::chrono::steady_clock::time_point last_show_{};
    struct {
        VkImageView view{};
        float uv_max[2]{1.0f, 1.0f}, aspect{};
    } last_picture_;
    bool redraw_only_{};
    void redraw_menu();
    // The fps counter (LiveSettings::fps_counter): its figure, and its picture, drawn again when the figure or the size changes.
    FpsCounter fps_;
    std::unique_ptr<overlay::Painter> fps_painter_;
    std::vector<std::uint32_t> fps_pixels_;
    Image fps_image_;
    int fps_drawn_{-1};
    float fps_scale_{};
    bool draw_fps(VkExtent2D window, vk::PictureTarget::Layer &layer);
    // Debugging (MHF_RUN_NOTE=<line|line>): what a test run is about, small in the bottom left corner, for who watches it.
    const char *const run_note_ = std::getenv("MHF_RUN_NOTE");
    Image note_image_;
    float note_scale_{};
    bool draw_note(VkExtent2D window, vk::PictureTarget::Layer &layer);
    // Above it, twice a second: the pictures a second, the fewest of the last ten seconds' halves, and of the last half second the longest
    // time between two pictures, the GPU's longest for one (with MHF_VK_GPU_TIME) and the in-between pictures nothing moved in.
    // Under it each picture's time as a bar: green on time at 120, yellow one refresh late, red later; the lines are 8.3 and 16.7 ms.
    struct RunFigures {
        std::optional<Clock::time_point> since, last;
        int pictures = 0, value = -1;
        double gap_ms = 0.0, gpu_ms = 0.0;
        std::array<int, 20> halves{};
        std::array<float, 240> times{}; // between one picture and the next, in ms: the graph, two seconds at 120
        std::size_t timed = 0;
        int unblended = 0; // in-between pictures of a flip that was not blended (a cut)
        std::size_t count = 0;
        std::string line, drawn;
        // The same for the monster's action (test_action.hpp), logged as it ends: "[arena] monster 27 action 3/8: ...".
        std::uint32_t action = 0;
        Clock::time_point action_since{};
        const Clock::time_point start = Clock::now();
        int action_pictures = 0, action_late = 0, action_unblended = 0;
        double action_gap_ms = 0.0, action_gpu_ms = 0.0;
        void end_action(Clock::time_point now);
        void shown(Clock::time_point now);
    } run_figures_;
    Image figures_image_;
    float figures_scale_{};
    std::vector<std::uint32_t> figures_pixels_;
    bool draw_figures(VkExtent2D window, vk::PictureTarget::Layer &layer);
    bool upload_picture(Image &image, const std::uint32_t *pixels, std::uint32_t w, std::uint32_t h);
    bool hidden_{}; // the batch being drawn is a part of the display the player left out (HudLayout::set_display)
    // The sharpness gauge on the game's blade (sharpness_blade.hpp, LiveSettings::sharpness_left), as the OpenGL renderer
    // draws it: the blade's columns as last measured in its texture, and whether its pieces are being drawn.
    void sharpness_overlay(const HudLayout::Box &box, const Setup &placed, const std::array<GpuVertex, 6> &sprite);
    struct BladeTexels {
        VkImageView view{};
        std::array<int, 4> rect{}; // the sprite's texels: x, y, width, height
        std::optional<std::array<float, 2>> columns; // the blade's, in the sprite's texture coordinates
    };
    std::optional<BladeTexels> blade_texels_;
    bool sharpness_pass_{};
    bool target_failed_{}; // failed_ for want of memory for a target: a lower internal resolution may do
    int scale_before_{};   // the internal resolution before the last change
    std::uint64_t scale_frame_{}; // the flip of that change
    bool memory_short_{};         // an image that is drawn with at the internal resolution, beside the targets, found no memory
    static constexpr std::uint64_t kOldImages = 9; // flips until the images of before a change are gone (retire_old_images)
    DescriptorTable descriptors_; // this frame's
    GpuTimes gpu_times_;
    GpuStepTimes gpu_steps_;
    GpuStepTimes::Frame step_frames_[kFrames];
    std::uint64_t step_end_{}; // the last mark of the frame read last
    VkQueryPool step_queries_{}; // GpuStepTimes::kMarks per frame (MHF_VK_GPU_STEPS)
    // The GPU is done with `step` here.
    void gpu_step(GpuStep step) {
        if (!gpu_steps_.on || !recording_) return;
        GpuStepTimes::Frame &m = step_frames_[static_cast<std::size_t>(current_frame_)];
        if (m.count == GpuStepTimes::kMarks) return;
        m.step[m.count] = static_cast<std::uint8_t>(step);
        api_.vkCmdWriteTimestamp(frames_[static_cast<std::size_t>(current_frame_)].main, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, step_queries_,
                                 static_cast<std::uint32_t>(current_frame_) * GpuStepTimes::kMarks + m.count++);
    }
    VkQueryPool timestamps_{}; // two per frame (MHF_VK_GPU_TIME, ShadowLoad)

    std::map<std::uint32_t, Target> targets_;
    Target *open_target_{}; // the render pass being recorded into
    // What the draws of the open render pass have bound and set: a draw sets only what changed, since a driver may
    // redo work for every bind or state set, the same as before or not (RADV re-emits the descriptors and uploads the
    // push constants again after every pipeline bind). Forgotten when the pass ends.
    struct Bound {
        bool valid{};
        VkPipeline pipeline{};
        VkImageView view{};
        VkSampler sampler{};
        VkDescriptorSet set{};
        VkBuffer vertices{};
        VkDeviceSize vertex_offset{};
        VkRect2D scissor{};
        float blend_constant[4]{};
        DrawConstants constants{};
    } bound_;
    std::unordered_map<std::uint64_t, CachedTexture> textures_;
    std::vector<std::uint32_t> pixels_; // a texture decoded on the CPU (HD text, dumps), the picture read back
    std::unique_ptr<textures::Replacer> replacer_; // the player's pack, the built-in textures and their loader
    std::unique_ptr<HdText> hd_text_;
    std::map<std::uint32_t, Image> hd_images_;     // the HD text pages' images, by the page's guest address
    bool pack_on_ = false;   // drawing the player's pack (the menu can turn it off)
    bool pack_mips_ = false; // its images get mip levels made here (the player's Mipmaps choice)
    std::size_t pack_bytes_ = 0, pack_budget_ = std::size_t(1024) << 20; // pack images on the GPU, and their limit
    // Pack images on the GPU, one image (with its mip levels) per image of the pack, shared by every cached texture drawn
    // with it.
    struct PackImage {
        Image image;
        std::size_t bytes{};
        std::uint64_t last_use{};
    };
    std::unordered_map<std::string, PackImage> pack_images_;
    // Pack images put on the GPU this flip: a scene arriving with dozens of them spreads them over a few flips.
    static constexpr unsigned kPackUploadsPerFlip = 6;
    unsigned pack_uploads_ = 0;
    std::uint64_t pack_replaced_ = 0, pack_reused_ = 0;
    std::uint16_t *seen_v_ = nullptr; // the lowest through-mode row drawn of the bound texture (packs)
    Backdrop tex_backdrop_ = Backdrop::none; // what texture_for() gave
    bool tex_mips_ = false, tex_hd_text_ = false; // what texture_for() gave: a pack image or HD page, HD text
    std::uint8_t tex_filter_ = 0;                 // and its pack [filtering]
    Image fallback_texture_, copy_image_, upload_image_, display_image_, overlay_image_, readback_image_;
    Buffer readback_buffer_;
    struct PendingReadback {
        bool active{};
        std::uint64_t serial{};
        std::uint32_t address{}, stride{}, format{}, width{}, height{};
    } pending_readback_;
    std::uint64_t overlay_generation_{~0ull};
    bool overlay_visible_{};
    Clock::time_point overlay_shown_at_{};

    // the batch being gathered
    std::vector<GpuVertex> batch_;
    Setup setup_;
    Target *current_{};
    HudLayout hud_; // HUD size and widescreen: where the game's 2D goes, as the OpenGL renderer places it
    std::uint32_t draw_layer_{gpu::DrawInfo::kNoLayer}, batch_layer_{gpu::DrawInfo::kNoLayer}; // of the draw under way, of the batch
    Setup placed_;                  // the batch being drawn, placed (HUD size, widescreen)
    Setup soft_setup_;              // the batch being drawn, softened where it meets the scene (soften)
    Setup effect_setup_;            // the batch being drawn, an effect drawn without writing the depth (projected shadows)
    std::vector<GpuVertex> widened_; // a weather overlay's vertices, widened to be drawn
    float picture_aspect_ = HudLayout::kPspAspect; // the shape the picture of this flip is shown at (widescreen)
    DrawKey state_key_{};
    bool have_state_{};
    std::uint64_t draw_serial_{}, prepared_serial_{~0ull};
    bool through_{};
    float tex_width_{1}, tex_height_{1};
    std::uint64_t frame_{1}; // flips so far, from 1
    std::uint64_t shown_{};
    std::uint64_t draws_this_frame_{};
    bool texture_self_sampled_{}; // texture_for() gave a copy of the target being drawn
    std::uint32_t texture_target_{};   // texture_for() gave this render target itself (VRAM offset + 1; 0: none)
    // In-between pictures also go out in the middle of a display list, where one batch has ended and the next has not
    // begun (tick_mid_list): what they took in total (Backend::tick_time).
    std::chrono::steady_clock::duration mid_list_time_{};
    std::uint32_t mid_list_checks_{}; // the clock is read at every 8th batch boundary only (a system call on some hosts)
    void tick_mid_list();
    void log_memory() const; // MHF_VK_MEM=1: what this renderer keeps, every 300 flips

    // Frame interpolation (enhancement, off by default; the same as the OpenGL renderer's). The game flips at 30 fps
    // and the output runs at factor_ times that: every flip is followed by factor_ - 1 pictures between it and the one
    // before, each drawn into scratch_ from the previous picture by drawing the flip's batches again, moved to that
    // moment. They are made only while the GE has no list to run (next_wakeup, tick).
    int factor_ = 1;
    int afforded_ = 1;       // the pictures a flip gets now (factor_ or a divisor of it, see affordable_factor)
    interpolation::LateFlips late_flips_;
    int planned_pictures_{}, pictures_made_{}; // of the flip being shown
    double between_ms_ = 0;  // what an in-between picture recently took the drawing thread (a running average)
    // The rest of the drawing thread's work per flip (the game's display lists, mostly), a running average: in-between
    // pictures are also shown in the middle of a list (tick_mid_list), so they get only the time it leaves.
    double other_ms_ = 0, between_spent_ms_ = 0;
    std::uint64_t flip_cpu_ns_ = 0;
    Clock::time_point flipped_at_{}, meant_at_{}; // the flip being shown; when the picture now made was meant to show (or none)
    float dump_phase_ = -1.0f;     // MHF_VK_DUMP: the picture's moment between two flips (1 the flip, -1 not paced)
    bool showing_between_ = false; // an in-between picture is being made: the game's batch being gathered stays open
    bool interpolate_ = false;
    std::vector<TapeEntry> tape_;          // batches since the last flip
    std::vector<TapeEntry> previous_;      // the last flip's batches that drew to the picture it showed
    // The lists of entries above change places at a flip rather than being made anew (each is big enough that making
    // it again from nothing every flip cost system calls): mine_ gathers the batches of a flip as it is shown.
    std::vector<TapeEntry> mine_;
    interpolation::EntryPool<TapeEntry> spare_; // entries done with, kept for their memory
    std::vector<Origin> batch_origins_;    // one per vertex of batch_
    std::vector<RawTriangle> raw_batch_;   // the batch's 3D triangles before clipping
    bool raw_complete_ = true;
    std::vector<Camera> cameras_;          // cameras used since the last flip (Origin::camera indexes them)
    std::vector<Camera> previous_cameras_; // the last flip's
    std::uint16_t camera_{kNoCamera};      // the last one found
    std::uint64_t camera_generation_{};    // Ge::camera_generation() when it was found
    // Drawing commands per vertex address since the flip. The entries stay from flip to flip (a new node for every address
    // at every flip was most of this thread's allocations); one from an earlier flip counts as none.
    struct DrawUses {
        std::uint64_t frame{};
        std::uint32_t count{};
    };
    FlatMap<DrawUses> draw_uses_; // by the vertices' address + 1
    std::uint32_t draw_use_{};             // of the current drawing command: tells repeated draws of a model apart
    interpolation::Replay replay_;         // the second design
    // The flip's matching and Replay::prepare, on a helper while this thread goes on with the game's next list (see
    // present_interpolated); finished before anything of the flip is read or changed again (finish_flip_work).
    interpolation::HelperPool::Background flip_work_;
    void finish_flip_work(std::chrono::microseconds patience = std::chrono::microseconds{0}) {
        replay_.tasks().finish(flip_work_, patience);
    }
    StepTimes step_times_;                 // MHF_VK_TIMES: where this renderer's drawing thread spends its time
    interpolation::PointHistory point_history_;
    std::set<std::uint32_t> touched_;      // render targets written by something other than batches (copies)
    bool previous_valid_ = false;
    Image slots_[2];                       // copies of the last two pictures shown
    int fill_slot_ = 0;
    Target scratch_;                       // where in-between pictures are drawn
    // Images that a recorded batch may still draw with: destroyed four flips after they were let go.
    std::vector<std::pair<std::uint64_t, Image>> retired_;
    // The flip being shown: what its pictures are made from.
    struct {
        const std::vector<TapeEntry> *now{}; // this flip's batches: previous_ once the flip has been recorded
        std::vector<TapeEntry> before;
        std::vector<Camera> cameras;        // of `now`
        std::vector<Camera> cameras_before; // the camera of `before` each one continues (or the same one)
        std::vector<int> partner;           // per batch of `now`: the 2D batch of `before` it continues, or -1
        std::uint32_t address{}, width{}, height{}, stride{}, format{};
        int before_slot{}, final_slot{};
        float uv_max[2]{1, 1};
        float aspect = HudLayout::kPspAspect; // the shape its pictures are shown at (widescreen)
        shadow::Pass shadow; // the shadows of its picture, for the in-between ones
        shadow::Pass shadow_before; // and of the flip before (its map still kept: shadow::kMaps), mixed with them
        std::uint64_t frame{};      // the frame it showed (its effects' shadow mask: shadow_masks_)
        std::uint64_t glowing{};    // and its glow, while its target still holds it (Target::glowing)
        fire::View fire_view;       // how its fires came to the screen
    } flip_;
    interpolation::Pacing pacing_;
    // MHF_VK_DUMP_EVEN=1 (with MHF_VK_DUMP, or alone for a test that looks at the pictures itself): every flip gets all its in-between pictures at even moments (0.25, 0.5,
    // 0.75 at 120), however slowly they come, so that a dump compares like with like. A testing aid: it slows the game.
    // With MHF_VK_DUMP_GATE=<file> neither the dump nor the even pictures begin before that file exists.
    bool even_pictures_ = std::getenv("MHF_VK_DUMP_EVEN") != nullptr && std::getenv("MHF_VK_DUMP_GATE") == nullptr;
    unsigned long long dump_gate_at_{}; // the picture the gate opened at
    // MHF_VK_BURST (see burst()): the pictures of a stretch of play, kept in memory until it is over.
    int burst_view_{}; // in split screen: which of the renderers this is
    void burst(const Image &picture, std::uint32_t width, std::uint32_t height);
    Image burst_small_;
    Buffer burst_buffer_;
    std::vector<std::pair<int, double>> burst_taken_; // each one's moment between two flips, and when it was shown (ms)
    bool burst_done_{};
    std::thread burst_writer_;
    std::atomic<bool> burst_writing_{};
    int burst_round_{};
    std::size_t burst_written_{}; // in the rounds before
    int even_step_ = 0;
    Clock::time_point last_flip_{};
    std::vector<GpuVertex> staging_; // the vertices of an in-between picture, uploaded at once
    struct Range {
        std::size_t first{}, count{}; // in the picture's upload
        std::size_t staged{};         // in staging_, for a batch worked on there
    };
    std::vector<Range> ranges_;
    FramePacingTotals pacing_totals_; // how often each case happened (MHF_INTERP_LOG)
    interpolation::PictureCost cost_;
    interpolation::InterpolationLog interpolation_log_;
    Clock::time_point present_start_{};

    // post-processing
    VkRenderPass post_pass_{};          // one colour image, cleared: SMAA's edges and weights, the blur
    VkPipelineLayout post_layout_{};    // up to three images (set_layout_ each), PostConstants
    std::vector<VkShaderModule> post_modules_;
    struct LabPipeline { // MHF_VK_LAB: a pipeline and what it is in each variant (0: the renderer's own)
        VkPipeline *member;
        std::vector<VkPipeline> made;
    };
    std::vector<LabPipeline> lab_;
    const std::string lab_folder_ = std::getenv("MHF_VK_LAB") != nullptr ? std::getenv("MHF_VK_LAB") : "";
    const int lab_variants_ = !lab_folder_.empty() && std::getenv("MHF_VK_LAB_VARIANTS") != nullptr ? std::clamp(std::atoi(std::getenv("MHF_VK_LAB_VARIANTS")), 0, 12) : 0;
    int draw_level_ = std::getenv("MHF_VK_DRAW_LEVEL") != nullptr ? std::clamp(std::atoi(std::getenv("MHF_VK_DRAW_LEVEL")), 0, 2) : 2; // shader_state
    std::uint64_t drawn_keeping_{}, drawn_discarding_{};
    int lab_variant_{}; // the one being made
    int lab_turn_{};    // and the one drawing
    void lab_make(std::initializer_list<VkPipeline *> members, const std::function<void()> &make);
    void lab_turn();
    // SMAA 1x (enhancement, off by default; LiveSettings::smaa), in compute: the edges in the visible 480x272 of a screen-sized
    // target as a list of pixels, then only for those their weights, what they become, and that written into the target.
    VkPipeline smaa_edge_{}, smaa_weight_{}, smaa_blend_{};
    VkDescriptorSetLayout smaa_set_layout_{};
    VkPipelineLayout smaa_layout_{};
    VkDescriptorPool smaa_pool_{}; // smaa_set_'s: made with the images
    VkDescriptorSet smaa_set_{};
    Buffer smaa_list_; // smaa_list.glsl
    Image smaa_area_, smaa_search_, smaa_color_, smaa_edges_, smaa_weights_;
    bool smaa_ready_{}, smaa_failed_{};
    std::uint32_t smaa_scene_address_{};
    std::uint64_t smaa_scene_frame_{}, smaa_done_frame_{}; // the flip whose 3D was drawn, whose SMAA ran
    // The in-game menu's background: the picture shrunk, cropped to the window's shape, blurred and darkened.
    static constexpr std::uint32_t kBlurW = 320, kBlurH = 180;
    VkPipeline blur_pipeline_{};
    Image blur_[2];
    VkFramebuffer blur_fb_[2]{};
    bool blur_failed_{};
    // What is beside a picture that does not fill the view (sides): its edges, 8 PSP pixels of each, and the sides made of
    // them, by turns this picture's and the last one's.
    static constexpr std::uint32_t kStripW = 16, kStripH = 272, kSidesW = 640, kSidesH = 272;
    const bool bridge_black_ = std::getenv("MHF_BRIDGE_BLACK") == nullptr || std::getenv("MHF_BRIDGE_BLACK")[0] != '0'; // 0: shown black
    const bool sides_on_ = std::getenv("MHF_SOFT_SIDES") == nullptr || std::getenv("MHF_SOFT_SIDES")[0] != '0'; // 0: black
    VkPipeline sides_pipeline_{};
    Image strip_, sides_[2];
    VkFramebuffer strip_fb_{}, sides_fb_[2]{};
    int sides_at_{};              // which was shown last
    std::uint64_t sides_shown_{}; // and when (shown_), in a view of what shape
    float sides_shape_{};
    Clock::time_point sides_time_{};
    bool sides_failed_{};

    // projected shadows
    std::unique_ptr<shadow::Planner> shadow_;
    bool depth_sampled_{};             // the render targets' depth can be read by a shader (else no shadows)
    bool shadow_tried_{}, shadow_ready_{};
    bool started_{}; // init() is done
    bool shadow_made_{}, shadow_made_ok_{}; // shadow_pipelines()
    bool shadow_no_maps_{};     // not ready for want of memory alone
    bool shadow_quality_due_{}; // the maps change their size with the next picture: no in-between picture needs those there are
    VkFormat shadow_depth_format_{}, shadow_mask_format_{};
    VkRenderPass shadow_map_pass_{};   // a map's kind and depth, loaded (cleared inside the pass when drawn anew)
    VkRenderPass shadow_color_pass_{}; // one colour image of kColorFormat, loaded: the factor, and the target applied to
    VkRenderPass shadow_mask_pass_{};  // the mask, with the target's depth (loaded, only tested)
    VkRenderPass shadow_mask_small_{}, shadow_mask_small_first_{}; // the same two without a depth: with frame interpolation (mask_down)
    VkRenderPass shadow_mask_first_{}; // the same, the mask cleared: what stays empty is kept (and read) compressed, unlike drawn over
    VkDescriptorSetLayout shadow_uniform_layout_{};
    VkDescriptorPool shadow_uniform_pool_{};
    VkPipelineLayout shadow_layout_{}; // the uniform block, four images, ShadowPieceConstants
    VkPipeline shadow_factor_mix_pipeline_{}, shadow_factor_min_pipeline_{}; // in-between pictures: two maps mixed, the player's over them
    VkPipeline shadow_map_pipeline_{}, shadow_factor_pipeline_{}, shadow_facing_pipeline_{}, shadow_clear_pipeline_{},
        shadow_soft_pipeline_{}, shadow_apply_pipeline_{};
    std::unordered_map<std::uint32_t, VkPipeline> shadow_mask_pipelines_; // by depth test and function, and into r or g
    // Each frame's uniform blocks: one buffer, written from the start every frame.
    struct ShadowUniformBuffer {
        Buffer buffer;
        VkDescriptorSet set{};
        VkDeviceSize used{};
    };
    static constexpr VkDeviceSize kShadowUniformBytes = 128u << 10u;
    std::array<ShadowUniformBuffer, kFrames> shadow_uniforms_{};
    VkDeviceSize shadow_uniform_align_{256};
    ShadowMap shadow_maps_[shadow::kMaps], shadow_seen_; // in-between pictures read the last two flips' (kMaps)
    ShadowMap shadow_small_; // the atlas: the player's own map, and those of the characters near the camera (shadow_figures.hpp)
    std::vector<shadow::KeptRange> map_calls_; // scratch of draw_shadow_map and draw_small_maps
    int figures_shown_{-1};  // MHF_SHADOW_FIGURES=ab: 1 while they have their fields, 0 while not
    // By size: as set, and half of it each way, which two players' go down to when the GPU has no time left (ShadowLoad). Both
    // are made at the start, so that the change itself costs nothing.
    Image shadow_factors_[2];
    VkFramebuffer shadow_factor_fbs_[2]{};
    Image shadow_softs_[2]; // the factor blurred, with the occlusion (shadow_soft.frag)
    VkFramebuffer shadow_soft_fbs_[2]{};
    bool shadow_half_{};    // from the last flip on: the second
    [[nodiscard]] bool shadows_whole() const { // two players' at full size, as long as the GPU has the time
        return live_->views.load(std::memory_order_relaxed) == 2 && scale_ <= 4;
    }
    static int shadow_down_asked() { // tests: that size, whatever the load
        static const int asked = std::getenv("MHF_SHADOW_DOWN") != nullptr ? std::atoi(std::getenv("MHF_SHADOW_DOWN")) : 0;
        return asked;
    }
    // Whether this view's frames are timed for ShadowLoad, as it tells at each flip.
    bool load_on_{};
    std::uint64_t shaded_frame_{}; // the last flip with shadows
    bool long_gap_{};              // since then the game stood still, as it does while a zone loads
    void tell_load(int pictures, std::uint32_t pixels);
    void leave_load();
    // What the last flips' pictures worked out of their shadows and their occlusion (shadow_kept.glsl), by generation: the
    // pictures in between find most of theirs there.
    struct ShadeKept {
        Image factor, ao;
        VkFramebuffer factor_fb{}, ao_fb{};
        std::uint64_t generation{}; // of the pass it is of; 0: none
        bool with_ao{};
    };
    std::array<ShadeKept, 3> shade_kept_; // a flip's, the one's before, and the one being drawn meanwhile
    // Ambient occlusion (an enhancement, with the projected shadows): worked out at the factor's size, then multiplied in.
    Image ao_depth_; // the scene's depth at its size
    VkFramebuffer ao_depth_fb_{};
    VkRenderPass ao_depth_pass_{};
    VkPipeline ao_depth_pipeline_{};
    Image ao_[2]; // as worked out, and with its pattern blurred out
    VkFramebuffer ao_fbs_[2]{};
    VkPipeline ao_pipeline_{}, ao_blur_pipeline_{};
    // Strong and narrow: shade where things touch. Chosen by eye on the console (4 and 150 before: a grey veil).
    const float ao_strength_ = [] { // MHF_AO: its strength (tests); the menu turns it on and off
        const char *e = std::getenv("MHF_AO");
        return e != nullptr ? static_cast<float>(std::atof(e)) : 3.9f;
    }();
    const float ao_radius_ = [] {
        const char *e = std::getenv("MHF_AO_RADIUS");
        return e != nullptr ? static_cast<float>(std::atof(e)) : 91.0f;
    }();
    Buffer shadow_facing_[2];          // the surfaces turned away from the sun (Planner::facing_count), by buffer
    Slice shadow_geometry_{};          // the map's pieces uploaded this pass (MapGeometry::uploaded)
    // Two masks, by the frame's parity: the in-between pictures read the shown flip's while the next flip's effects are
    // drawn into the other (with one, they read it cleared or half drawn again: shadows under dust flickered).
    Image shadow_masks_[2];
    VkFramebuffer shadow_mask_fbs_[2]{};
    VkImageView shadow_mask_depths_[2]{};  // the target depth each mask's framebuffer tests against
    std::uint64_t shadow_mask_frames_[2]{};
    int shadow_mask_downs_[2]{1, 1}; // the picture's pixels per pixel of it, each way
    // The factor's size: shadow_soft.frag reads the mask once for each pixel of that, so more of it was drawn for nothing. (Tested
    // against the scene's depth, as without frame interpolation, it is as big as that.)
    [[nodiscard]] int mask_down() const { return interpolate_ ? shadow_down() : 1; }
    [[nodiscard]] int shadow_down() const;
    // Then its pass has no depth of its own, and draw_mask.frag may read the scene's.
    [[nodiscard]] bool mask_reads_depth() const { return interpolate_ && depth_sampled_; }
    const bool soft_mask_ = std::getenv("MHF_SOFT_MASK") == nullptr || std::getenv("MHF_SOFT_MASK")[0] != '0'; // 0: ends where the ground cuts it
    std::uint64_t shadow_texture_hash_{}, tex_hash_{}; // the texture texture_for() gave; that of the draw being captured
    float shadow_texture_holes_{-1.0f}, tex_holes_{-1.0f};
    // The game's fires (LiveSettings::fire): what is drawn of them in this flip (fire::Level), what the current texture shows
    // of one, where the current draw is from the eye, and the fires on the screen.
    int fire_level_{fire::kOriginal};
    fire::Kind tex_fire_{fire::Kind::None};
    std::array<float, 3> draw_eye_{};
    fire::View draw_view_{};
    DepthLine draw_depth_{}, batch_depth_{}; // of the draw, and of the batch being gathered
    // Particles softened where they meet the scene (soften); MHF_SOFT_PARTICLES=0 leaves them as the game has them.
    const bool soft_long_ = std::getenv("MHF_SOFT_LONG") == nullptr || std::getenv("MHF_SOFT_LONG")[0] != '0'; // 0: over 20 units on the ground too
    bool soft_particles_ = std::getenv("MHF_SOFT_PARTICLES") == nullptr || std::atoi(std::getenv("MHF_SOFT_PARTICLES")) != 0;
    bool open_soft_{}; // the open pass is the one into the colour alone
    fire::Fires fires_;
    // The flames drawn anew: gathered while the 3D is drawn, drawn where the 2D over it begins, all in one pass.
    struct Flame {
        fire::Sheet sheet;
        std::array<float, 3> middle{}; // from the eye
        float height{};                // of the game's picture, in the world's units
        float power{1.0f}, seconds{}, noise{}, leans{};
        bool glows{};
    };
    std::vector<Flame> flames_;
    fire::View fire_view_{};
    std::vector<FireVertex> fire_vertices_;
    std::vector<GpuVertex> fire_batch_;
    bool fire_tried_{}, fire_ready_{};
    VkPipelineLayout fire_layout_{};
    VkPipeline fire_flame_pipeline_{}, fire_light_pipeline_{};
    // HDR (Context::hdr): the flames into the glow, and what is drawn over them out of it again.
    VkRenderPass glow_pass_{}, glow_first_{}; // the latter for a picture's first
    VkPipeline fire_glow_pipeline_{}, cover_pipeline_{}, light_pipeline_{};
    VkShaderModule cover_fs_{};
    std::uint64_t glows_{}; // Target::glowing's last
    struct Cover { // a draw over a picture that glows, kept until the glow is needed or the commands end
        Target *target{};
        DrawConstants constants{};
        VkRect2D scissor{};
        VkDescriptorSet texture{};
        Slice vertices;
        std::uint32_t count{};
        bool light{}; // it glows itself (Setup::glows)
    };
    std::vector<Cover> covers_;
    struct MaskDraw { // an effect's draw into the shadows' mask, kept until the mask is read or the scene's depth changes
        Target *target{};
        std::uint64_t frame{};
        bool between{};
        VkPipeline pipeline{};
        DrawConstants constants{};
        VkRect2D scissor{};
        float blend_constant[4]{};
        VkDescriptorSet texture{};
        Slice vertices;
        std::uint32_t count{};
    };
    std::vector<MaskDraw> masks_, masks_drawn_; // (the second: the first's memory while they are drawn)
    bool covers_read_depth_{}; // one of them is tested against the scene's depth as it is when they are drawn
    hdr::Effects effects_;
    float effects_share_{}; // how much an effect glows at most (hdr::effects_share); 0: none does
    bool glow_tried_{}, glow_ready_{};
    std::uint32_t lights_told_{}, covers_told_{}, glow_pictures_{};
    int shadow_texture_zone_{-1}, tex_zone_{-1};
    std::uint32_t draw_triangles_{};   // of the draw under way (Setup::largest_draw)
    // Whether each batch of the flip shown is an effect drawn without depth: worked out at its first in-between picture.
    std::vector<std::uint8_t> between_checks_;
    std::uint64_t between_flip_{}, between_checks_flip_{~0ull};
};

// ---------------------------------------------------------------- memory

bool VulkanBackend::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host, Buffer &out) {
    auto info = vk::make<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (!vk::check(api_.vkCreateBuffer(dev_, &info, nullptr, &out.buffer), "vkCreateBuffer")) return false;
    VkMemoryRequirements req{};
    api_.vkGetBufferMemoryRequirements(dev_, out.buffer, &req);
    const std::uint32_t type = host ? c_->memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
                                    : c_->memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    auto alloc = vk::make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = type;
    if (type == UINT32_MAX || !vk::check(api_.vkAllocateMemory(dev_, &alloc, nullptr, &out.memory), "vkAllocateMemory")) {
        api_.vkDestroyBuffer(dev_, out.buffer, nullptr);
        out = {};
        return false;
    }
    api_.vkBindBufferMemory(dev_, out.buffer, out.memory, 0);
    if (host) {
        void *p = nullptr;
        if (!vk::check(api_.vkMapMemory(dev_, out.memory, 0, VK_WHOLE_SIZE, 0, &p), "vkMapMemory")) {
            destroy_buffer(out);
            return false;
        }
        out.mapped = static_cast<std::uint8_t *>(p);
    }
    out.size = size;
    return true;
}

void VulkanBackend::destroy_buffer(Buffer &b) {
    if (b.buffer != VK_NULL_HANDLE) api_.vkDestroyBuffer(dev_, b.buffer, nullptr);
    if (b.memory != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, b.memory, nullptr);
    b = {};
}

bool VulkanBackend::create_image(std::uint32_t w, std::uint32_t h, VkFormat format, VkImageUsageFlags usage,
                                 VkImageAspectFlags aspect, Image &out, std::uint32_t levels) {
    auto info = vk::make<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {std::max(w, 1u), std::max(h, 1u), 1};
    info.mipLevels = std::max(levels, 1u);
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!vk::check(api_.vkCreateImage(dev_, &info, nullptr, &out.image), "vkCreateImage")) return false;
    VkMemoryRequirements req{};
    api_.vkGetImageMemoryRequirements(dev_, out.image, &req);
    auto alloc = vk::make<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = c_->memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (alloc.memoryTypeIndex == UINT32_MAX) alloc.memoryTypeIndex = c_->memory_type(req.memoryTypeBits, 0);
    if (!vk::check(api_.vkAllocateMemory(dev_, &alloc, nullptr, &out.memory), "vkAllocateMemory (image)")) {
        api_.vkDestroyImage(dev_, out.image, nullptr);
        out = {};
        return false;
    }
    api_.vkBindImageMemory(dev_, out.image, out.memory, 0);
    auto view = vk::make<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    view.image = out.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {aspect, 0, info.mipLevels, 0, 1};
    if (!vk::check(api_.vkCreateImageView(dev_, &view, nullptr, &out.view), "vkCreateImageView")) {
        destroy_image(out);
        return false;
    }
    out.width = w;
    out.height = h;
    out.format = format;
    out.levels = info.mipLevels;
    return true;
}

void VulkanBackend::destroy_image(Image &image) {
    if (image.view != VK_NULL_HANDLE) api_.vkDestroyImageView(dev_, image.view, nullptr);
    if (image.image != VK_NULL_HANDLE) api_.vkDestroyImage(dev_, image.image, nullptr);
    if (image.memory != VK_NULL_HANDLE) api_.vkFreeMemory(dev_, image.memory, nullptr);
    image = {};
}

void VulkanBackend::discard_image(Image &image) {
    if (image.image == VK_NULL_HANDLE) return;
    Image gone = image;
    image = {};
    if (blade_texels_ && blade_texels_->view == gone.view) blade_texels_.reset();
    if (last_picture_.view == gone.view) last_picture_.view = VK_NULL_HANDLE;
    // Views of it may sit in this frame's descriptor cache: forget them before the handle can be reused.
    descriptors_.forget(gone.view);
    if (interpolate_ || live_->shadow.load(std::memory_order_relaxed)) {
        // A recorded batch may still draw with it in an in-between picture, and the projected shadows' maps with its
        // alpha: kept a few flips (retire_old_images).
        retired_.emplace_back(frame_, gone);
        return;
    }
    frames_[static_cast<std::size_t>(current_frame_)].garbage.push_back([this, gone]() mutable { destroy_image(gone); });
}

// Images let go of more than four flips ago are destroyed once the GPU is done with this frame.
void VulkanBackend::retire_old_images() {
    for (auto i = retired_.begin(); i != retired_.end();) {
        if (i->first + 4 < frame_ || (!interpolate_ && !live_->shadow.load(std::memory_order_relaxed))) {
            Image gone = i->second;
            frames_[static_cast<std::size_t>(current_frame_)].garbage.push_back([this, gone]() mutable { destroy_image(gone); });
            i = retired_.erase(i);
        } else {
            ++i;
        }
    }
}

VulkanBackend::Slice VulkanBackend::allocate(VkDeviceSize size, VkDeviceSize align) {
    Arena &a = frames_[static_cast<std::size_t>(current_frame_)].arena;
    for (;;) {
        if (a.chunk < a.chunks.size()) {
            Buffer &b = a.chunks[a.chunk];
            const VkDeviceSize at = (a.used + align - 1) / align * align;
            if (at + size <= b.size) {
                a.used = at + size;
                a.total += size;
                return {b.buffer, at, b.mapped + at};
            }
            ++a.chunk;
            a.used = 0;
            continue;
        }
        Buffer b;
        const TimedScope timed_step(step_times_, kArenaGrow);
        if (!create_buffer(std::max(kArenaChunk, size), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                                            VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, b)) {
            return {};
        }
        a.chunks.push_back(b);
        a.chunk = a.chunks.size() - 1;
        a.used = 0;
    }
}

// ---------------------------------------------------------------- set-up

bool VulkanBackend::init() {
    // Projected shadows read the targets' depth: a format that can also be sampled is taken first (D32_SFLOAT and D16_UNORM
    // always can).
    for (const bool sampled : {true, false}) {
        for (const VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D16_UNORM}) {
            const VkFormatFeatureFlags wanted =
                VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | (sampled ? VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT : 0u);
            if (depth_format_ == VK_FORMAT_UNDEFINED && c_->format_supports(f, wanted)) {
                depth_format_ = f;
                depth_sampled_ = sampled;
            }
        }
    }
    if (depth_format_ == VK_FORMAT_UNDEFINED) {
        std::fprintf(stderr, "[vulkan] no depth format\n");
        return false;
    }
    live_->fire_available = true;
    choose_fire();
    for (Frame &f : frames_) {
        auto pool = vk::make<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        pool.queueFamilyIndex = c_->queue_family;
        if (!vk::check(api_.vkCreateCommandPool(dev_, &pool, nullptr, &f.pool), "vkCreateCommandPool")) return false;
        auto alloc = vk::make<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        alloc.commandPool = f.pool;
        alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = 2;
        VkCommandBuffer cmds[2]{};
        if (!vk::check(api_.vkAllocateCommandBuffers(dev_, &alloc, cmds), "vkAllocateCommandBuffers")) return false;
        f.upload = cmds[0];
        f.main = cmds[1];
        auto fence = vk::make<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
        if (!vk::check(api_.vkCreateFence(dev_, &fence, nullptr, &f.fence), "vkCreateFence")) return false;
        auto sem = vk::make<VkSemaphoreCreateInfo>(VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
        if (!vk::check(api_.vkCreateSemaphore(dev_, &sem, nullptr, &f.acquired), "vkCreateSemaphore")) return false;
    }
    for (std::uint32_t i = 0; i < samplers_.size(); ++i) {
        auto s = vk::make<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
        s.magFilter = s.minFilter = (i & 1u) != 0 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        s.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        s.addressModeU = (i & 2u) != 0 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        s.addressModeV = (i & 4u) != 0 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
        s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        s.maxLod = 0.0f;
        if (!vk::check(api_.vkCreateSampler(dev_, &s, nullptr, &samplers_[i]), "vkCreateSampler")) return false;
    }
    if (c_->features.samplerAnisotropy) anisotropy_ = std::clamp(c_->properties.limits.maxSamplerAnisotropy, 1.0f, 16.0f);
    pack_mips_ = live_->texture_pack_mipmaps.load() || std::getenv("MHF_TEXTURE_PACK_MIPMAPS") != nullptr;
    if (replacer_->pack() != nullptr) {
        std::fprintf(stderr, "[vulkan] anisotropic filtering %gx (up to %gx), texture pack mipmaps %s\n",
                     static_cast<double>(std::clamp(static_cast<float>(live_->texture_pack_anisotropy.load()), 1.0f, anisotropy_)),
                     static_cast<double>(anisotropy_), pack_mips_ ? "made" : "the pack's own");
    }
    if (!create_pipelines()) return false;
    const char *time_asked = std::getenv("MHF_VK_GPU_TIME");
    { // two players' ShadowLoad needs them too
        const bool told = time_asked != nullptr && time_asked[0] == '1';
        const float period = c_->properties.limits.timestampPeriod;
        auto pool = vk::make<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
        pool.queryType = VK_QUERY_TYPE_TIMESTAMP;
        pool.queryCount = 2 * kFrames;
        if (c_->timestamp_bits == 0 || period <= 0.0f) {
            if (told) std::fprintf(stderr, "[vulkan] MHF_VK_GPU_TIME: the queue writes no timestamps\n");
        } else if (vk::check(api_.vkCreateQueryPool(dev_, &pool, nullptr, &timestamps_), "vkCreateQueryPool")) {
            gpu_times_.on = told;
            gpu_times_.ns_per_tick = static_cast<double>(period);
            gpu_times_.mask = c_->timestamp_bits >= 64 ? ~0ull : (1ull << c_->timestamp_bits) - 1u;
            pool.queryCount = GpuStepTimes::kMarks * static_cast<std::uint32_t>(kFrames);
            gpu_steps_.on = told && std::getenv("MHF_VK_GPU_STEPS") != nullptr &&
                            vk::check(api_.vkCreateQueryPool(dev_, &pool, nullptr, &step_queries_), "vkCreateQueryPool (steps)");
        }
    }
    if (!begin_frame()) return false;
    // A white texel for draws whose texture cannot be had, and the screen copy's images.
    const VkImageUsageFlags sampled = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!create_image(1, 1, kColorFormat, sampled, VK_IMAGE_ASPECT_COLOR_BIT, fallback_texture_) ||
        !create_image(480, 272, kColorFormat, sampled, VK_IMAGE_ASPECT_COLOR_BIT, readback_image_) ||
        !create_buffer(480u * 272u * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, readback_buffer_)) {
        return false;
    }
    Frame &f = frames_[static_cast<std::size_t>(current_frame_)];
    initialize_layout(f.main, fallback_texture_.image, VK_IMAGE_ASPECT_COLOR_BIT);
    initialize_layout(f.main, readback_image_.image, VK_IMAGE_ASPECT_COLOR_BIT);
    VkClearColorValue white{{1.0f, 1.0f, 1.0f, 1.0f}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    api_.vkCmdClearColorImage(f.main, fallback_texture_.image, VK_IMAGE_LAYOUT_GENERAL, &white, 1, &range);
    barrier(f.main);
    // The effects that are on, now: made with their first picture they held it up for a fifth of a second where the driver
    // had not kept them yet (the first start after an update).
    const auto from = Clock::now();
    if (live_->shadow.load(std::memory_order_relaxed)) shadow_pipelines();
    if (live_->smaa.load(std::memory_order_relaxed)) smaa_setup();
    if (c_->hdr) glow_setup();
    if (fire_level_ >= fire::kFlames) fire_setup();
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - from).count();
    if (ms >= 1.0) std::fprintf(stderr, "[vulkan] effects made in %.1f ms\n", ms);
    std::fprintf(stderr, "[vulkan] renderer ready: scale %d, depth format %d%s\n", scale_, static_cast<int>(depth_format_),
                 target_ != nullptr ? "" : ", off screen");
    return started_ = true;
}

VulkanBackend::~VulkanBackend() {
    finish_flip_work();
    c_->shadow_load.leave(this);
    if (burst_writer_.joinable()) burst_writer_.join();
    if (dev_ == nullptr) return;
    // Nothing more is recorded: what was not submitted is dropped, and everything is freed at once.
    open_target_ = nullptr;
    // Only this renderer's own work is waited for: others may share the device (split screen).
    for (Frame &f : frames_) {
        if (f.submitted) api_.vkWaitForFences(dev_, 1, &f.fence, VK_TRUE, UINT64_MAX);
    }
    for (auto &[address, rt] : targets_) {
        if (rt.framebuffer != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, rt.framebuffer, nullptr);
        if (rt.color_only != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, rt.color_only, nullptr);
        if (rt.glow_fb != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, rt.glow_fb, nullptr);
        destroy_image(rt.color);
        destroy_image(rt.depth);
        destroy_image(rt.glow);
    }
    targets_.clear();
    for (Frame &f : frames_) {
        for (auto &g : f.garbage) g();
        f.garbage.clear();
        for (Buffer &b : f.arena.chunks) destroy_buffer(b);
        for (VkDescriptorPool p : f.descriptor_pools) api_.vkDestroyDescriptorPool(dev_, p, nullptr);
        if (f.pool != VK_NULL_HANDLE) api_.vkDestroyCommandPool(dev_, f.pool, nullptr);
        if (f.fence != VK_NULL_HANDLE) api_.vkDestroyFence(dev_, f.fence, nullptr);
        if (f.acquired != VK_NULL_HANDLE) api_.vkDestroySemaphore(dev_, f.acquired, nullptr);
    }
    for (auto &[key, t] : textures_) destroy_image(t.image);
    for (auto &[name, p] : pack_images_) destroy_image(p.image);
    for (auto &[address, image] : hd_images_) destroy_image(image);
    for (auto &[flip, image] : retired_) destroy_image(image);
    if (scratch_.framebuffer != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, scratch_.framebuffer, nullptr);
    if (scratch_.color_only != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, scratch_.color_only, nullptr);
    if (scratch_.glow_fb != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, scratch_.glow_fb, nullptr);
    destroy_image(scratch_.glow);
    destroy_image(scratch_.color);
    destroy_image(scratch_.depth);
    for (Image &slot : slots_) destroy_image(slot);
    for (Image *i : {&fallback_texture_, &copy_image_, &upload_image_, &display_image_, &overlay_image_, &readback_image_, &fps_image_, &note_image_, &figures_image_}) {
        destroy_image(*i);
    }
    destroy_buffer(readback_buffer_);
    for (VkFramebuffer fb : {blur_fb_[0], blur_fb_[1], strip_fb_, sides_fb_[0], sides_fb_[1]}) {
        if (fb != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, fb, nullptr);
    }
    for (Image *i : {&smaa_area_, &smaa_search_, &smaa_color_, &smaa_edges_, &smaa_weights_, &blur_[0], &blur_[1],
                     &strip_, &sides_[0], &sides_[1]}) destroy_image(*i);
    for (LabPipeline &p : lab_) {
        *p.member = p.made[0];
        for (std::size_t i = 1; i < p.made.size(); ++i) {
            if (p.made[i] != VK_NULL_HANDLE) api_.vkDestroyPipeline(dev_, p.made[i], nullptr);
        }
    }
    for (VkPipeline p : {smaa_edge_, smaa_weight_, smaa_blend_, blur_pipeline_, sides_pipeline_}) {
        if (p != VK_NULL_HANDLE) api_.vkDestroyPipeline(dev_, p, nullptr);
    }
    static_assert(shadow::kMaps == 3);
    for (ShadowMap *m : {&shadow_maps_[0], &shadow_maps_[1], &shadow_maps_[2], &shadow_seen_, &shadow_small_}) {
        if (m->framebuffer != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, m->framebuffer, nullptr);
        destroy_image(m->kind);
        destroy_image(m->depth);
    }
    for (ShadeKept &k : shade_kept_) {
        for (VkFramebuffer fb : {k.factor_fb, k.ao_fb}) {
            if (fb != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, fb, nullptr);
        }
        destroy_image(k.factor);
        destroy_image(k.ao);
    }
    for (VkFramebuffer fb : {shadow_factor_fbs_[0], shadow_factor_fbs_[1], shadow_soft_fbs_[0], shadow_soft_fbs_[1], shadow_mask_fbs_[0], shadow_mask_fbs_[1], ao_fbs_[0], ao_fbs_[1], ao_depth_fb_}) {
        if (fb != VK_NULL_HANDLE) api_.vkDestroyFramebuffer(dev_, fb, nullptr);
    }
    for (Image &i : shadow_factors_) destroy_image(i);
    for (Image &i : shadow_softs_) destroy_image(i);
    for (Image &i : ao_) destroy_image(i);
    destroy_image(ao_depth_);
    for (Image &m : shadow_masks_) destroy_image(m);
    for (Buffer &b : shadow_facing_) destroy_buffer(b);
    for (ShadowUniformBuffer &u : shadow_uniforms_) destroy_buffer(u.buffer);
    for (VkPipeline p : {shadow_map_pipeline_, shadow_factor_pipeline_, shadow_facing_pipeline_, shadow_clear_pipeline_, shadow_soft_pipeline_, shadow_apply_pipeline_,
                         shadow_factor_mix_pipeline_, shadow_factor_min_pipeline_, ao_depth_pipeline_, ao_pipeline_, ao_blur_pipeline_,
                         fire_flame_pipeline_, fire_light_pipeline_, fire_glow_pipeline_, cover_pipeline_, light_pipeline_}) {
        if (p != VK_NULL_HANDLE) api_.vkDestroyPipeline(dev_, p, nullptr);
    }
    for (auto &[key, p] : shadow_mask_pipelines_) api_.vkDestroyPipeline(dev_, p, nullptr);
    if (shadow_layout_ != VK_NULL_HANDLE) api_.vkDestroyPipelineLayout(dev_, shadow_layout_, nullptr);
    if (fire_layout_ != VK_NULL_HANDLE) api_.vkDestroyPipelineLayout(dev_, fire_layout_, nullptr);
    if (shadow_uniform_pool_ != VK_NULL_HANDLE) api_.vkDestroyDescriptorPool(dev_, shadow_uniform_pool_, nullptr);
    if (shadow_uniform_layout_ != VK_NULL_HANDLE) api_.vkDestroyDescriptorSetLayout(dev_, shadow_uniform_layout_, nullptr);
    for (VkRenderPass pass : {shadow_map_pass_, shadow_color_pass_, shadow_mask_pass_, shadow_mask_first_, shadow_mask_small_, shadow_mask_small_first_, ao_depth_pass_, glow_pass_, glow_first_}) {
        if (pass != VK_NULL_HANDLE) api_.vkDestroyRenderPass(dev_, pass, nullptr);
    }
    for (VkShaderModule m : post_modules_) api_.vkDestroyShaderModule(dev_, m, nullptr);
    if (post_layout_ != VK_NULL_HANDLE) api_.vkDestroyPipelineLayout(dev_, post_layout_, nullptr);
    if (post_pass_ != VK_NULL_HANDLE) api_.vkDestroyRenderPass(dev_, post_pass_, nullptr);
    if (smaa_pool_ != VK_NULL_HANDLE) api_.vkDestroyDescriptorPool(dev_, smaa_pool_, nullptr);
    if (smaa_layout_ != VK_NULL_HANDLE) api_.vkDestroyPipelineLayout(dev_, smaa_layout_, nullptr);
    if (smaa_set_layout_ != VK_NULL_HANDLE) api_.vkDestroyDescriptorSetLayout(dev_, smaa_set_layout_, nullptr);
    destroy_buffer(smaa_list_);
    for (auto &[key, p] : pipelines_) api_.vkDestroyPipeline(dev_, p, nullptr);
    for (VkSampler s : samplers_) {
        if (s != VK_NULL_HANDLE) api_.vkDestroySampler(dev_, s, nullptr);
    }
    for (auto &[bits, s] : mip_samplers_) api_.vkDestroySampler(dev_, s, nullptr);
    for (VkShaderModule m : {draw_vs_, draw_fs_, draw_soft_fs_, draw_mask_fs_}) {
        if (m != VK_NULL_HANDLE) api_.vkDestroyShaderModule(dev_, m, nullptr);
    }
    c_->save_pipeline_cache(true);
    if (draw_layout_ != VK_NULL_HANDLE) api_.vkDestroyPipelineLayout(dev_, draw_layout_, nullptr);
    if (draw_soft_layout_ != VK_NULL_HANDLE) api_.vkDestroyPipelineLayout(dev_, draw_soft_layout_, nullptr);
    if (set_layout_ != VK_NULL_HANDLE) api_.vkDestroyDescriptorSetLayout(dev_, set_layout_, nullptr);
    if (target_pass_ != VK_NULL_HANDLE) api_.vkDestroyRenderPass(dev_, target_pass_, nullptr);
    if (timestamps_ != VK_NULL_HANDLE) api_.vkDestroyQueryPool(dev_, timestamps_, nullptr);
    if (step_queries_ != VK_NULL_HANDLE) api_.vkDestroyQueryPool(dev_, step_queries_, nullptr);
}

bool VulkanBackend::create_pipelines() {
    const auto module = [&](const std::uint32_t *code, std::size_t bytes, VkShaderModule &out) {
        auto info = vk::make<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        info.codeSize = bytes;
        info.pCode = code;
        return vk::check(api_.vkCreateShaderModule(dev_, &info, nullptr, &out), "vkCreateShaderModule");
    };
    if (!module(vk::kDrawVertSpirv, sizeof vk::kDrawVertSpirv, draw_vs_) ||
        !module(vk::kDrawFragSpirv, sizeof vk::kDrawFragSpirv, draw_fs_) ||
        !module(vk::kDrawSoftFragSpirv, sizeof vk::kDrawSoftFragSpirv, draw_soft_fs_) ||
        !module(vk::kDrawMaskFragSpirv, sizeof vk::kDrawMaskFragSpirv, draw_mask_fs_)) {
        return false;
    }
    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    auto set = vk::make<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set.bindingCount = 1;
    set.pBindings = &binding;
    if (!vk::check(api_.vkCreateDescriptorSetLayout(dev_, &set, nullptr, &set_layout_), "vkCreateDescriptorSetLayout")) return false;
    const VkDescriptorSetLayout two_sets[2] = {set_layout_, set_layout_};
    const auto layout = [&](std::uint32_t push_size, std::uint32_t sets, VkPipelineLayout &out) {
        VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, push_size};
        auto info = vk::make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        info.setLayoutCount = sets;
        info.pSetLayouts = two_sets;
        info.pushConstantRangeCount = 1;
        info.pPushConstantRanges = &range;
        return vk::check(api_.vkCreatePipelineLayout(dev_, &info, nullptr, &out), "vkCreatePipelineLayout");
    };
    if (!layout(sizeof(DrawConstants), 1, draw_layout_) || !layout(sizeof(DrawConstants), 2, draw_soft_layout_)) return false;

    // Render targets stay in the GENERAL layout, so that drawing, sampling and copies need only barriers between them.
    VkAttachmentDescription attachments[2]{};
    attachments[0].format = kColorFormat;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = attachments[0].finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    attachments[1] = attachments[0];
    attachments[1].format = depth_format_;
    VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_GENERAL}, depth_ref{1, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;
    subpass.pDepthStencilAttachment = &depth_ref;
    auto pass = vk::make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
    pass.attachmentCount = 2;
    pass.pAttachments = attachments;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    if (!vk::check(api_.vkCreateRenderPass(dev_, &pass, nullptr, &target_pass_), "vkCreateRenderPass")) return false;

    return true;
}

VkPipeline VulkanBackend::make_pipeline(const PipelineKey &key, int mask) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, draw_vs_, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, draw_fs_, "main", nullptr};
    const bool soft = mask == 0 && (key.shader & kSoftShader) != 0;
    if (soft) stages[1].module = draw_soft_fs_;
    if (mask >= 3) stages[1].module = cover_fs_;
    const bool cut = (mask == 1 || mask == 2) && mask_reads_depth();
    if (cut) stages[1].module = draw_mask_fs_;
    const std::int32_t state = mask != 0 ? 0 : key.shader & ~kSoftShader;
    const VkSpecializationMapEntry state_entry{0, 0, sizeof state};
    const VkSpecializationInfo made_for{1, &state_entry, sizeof state, &state};
    stages[1].pSpecializationInfo = &made_for;
    VkVertexInputBindingDescription binding{0, sizeof(GpuVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attributes[5] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(GpuVertex, x)},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(GpuVertex, u)},
        {2, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(GpuVertex, color)},
        {3, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(GpuVertex, spec)},
        {4, 0, VK_FORMAT_R32_SFLOAT, offsetof(GpuVertex, fog)},
    };
    auto input = vk::make<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = 5;
    input.pVertexAttributeDescriptions = attributes;
    auto assembly = vk::make<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto viewport = vk::make<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    auto raster = vk::make<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.depthClampEnable = c_->features.depthClamp ? VK_TRUE : VK_FALSE; // as GL_DEPTH_CLAMP
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    auto multisample = vk::make<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    auto depth = vk::make<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    static constexpr VkCompareOp compares[8] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_EQUAL,
                                                VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_LESS, VK_COMPARE_OP_LESS_OR_EQUAL,
                                                VK_COMPARE_OP_GREATER, VK_COMPARE_OP_GREATER_OR_EQUAL};
    depth.depthTestEnable = soft ? VK_FALSE : VkBool32{key.depth_test}; // the shader reads the depth itself
    depth.depthWriteEnable = key.depth_write;
    depth.depthCompareOp = compares[key.depth_compare & 7u];
    static constexpr VkBlendOp ops[6] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT,
                                         VK_BLEND_OP_MIN, VK_BLEND_OP_MAX, VK_BLEND_OP_MAX};
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = key.blend;
    blend.srcColorBlendFactor = static_cast<VkBlendFactor>(key.src);
    blend.dstColorBlendFactor = static_cast<VkBlendFactor>(key.dst);
    blend.colorBlendOp = ops[std::min<std::uint32_t>(key.op, 5u)];
    // The source alpha is written as it is (the PSP keeps no blended alpha).
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = key.write_mask;
    if (mask >= 3) { // the shader tests the depth
        depth.depthTestEnable = depth.depthWriteEnable = VK_FALSE;
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = mask == 4 ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
        blend.dstColorBlendFactor = mask == 4 ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
    } else if (mask != 0) {
        // The shadows' mask (shadow_mask_effect): how much is covered gathered as 1 - (1 - a)(1 - b), the nearest depth kept.
        depth.depthWriteEnable = VK_FALSE;
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.alphaBlendOp = VK_BLEND_OP_MIN;
        blend.colorWriteMask = (mask == 2 ? VK_COLOR_COMPONENT_G_BIT : VK_COLOR_COMPONENT_R_BIT) | VK_COLOR_COMPONENT_A_BIT;
    }
    auto blending = vk::make<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blending.attachmentCount = 1;
    blending.pAttachments = &blend;
    const VkDynamicState dynamic_states[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    auto dynamic = vk::make<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = 3;
    dynamic.pDynamicStates = dynamic_states;
    auto info = vk::make<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamic;
    info.layout = soft || cut || mask >= 3 ? draw_soft_layout_ : draw_layout_;
    info.renderPass = mask >= 3 ? glow_pass_ : mask != 0 ? (interpolate_ ? shadow_mask_small_ : shadow_mask_pass_) : soft ? shadow_color_pass_ : target_pass_;
    VkPipeline p{};
    const gpu::LateFlips::Scope timed(gpu::LateFlips::kPipelines);
    if (!vk::check(api_.vkCreateGraphicsPipelines(dev_, c_->pipeline_cache, 1, &info, nullptr, &p), "vkCreateGraphicsPipelines")) {
        return VK_NULL_HANDLE;
    }
    return p;
}

VkPipeline VulkanBackend::pipeline_for(const PipelineKey &key) {
    const auto packed = key.packed();
    if (const auto it = pipelines_.find(packed); it != pipelines_.end()) return it->second;
    const auto started = Clock::now();
    const VkPipeline p = make_pipeline(key);
    const double ms = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
    if (ms > 20.0) std::fprintf(stderr, "[vulkan] pipeline %zu took %.0f ms\n", pipelines_.size() + 1, ms);
    pipelines_.emplace(packed, p);
    c_->pipeline_cache_changed();
    return p;
}

VkDescriptorSet VulkanBackend::descriptor_for(VkImageView view, VkSampler sampler) {
    if (const VkDescriptorSet known = descriptors_.find(view, sampler); known != VK_NULL_HANDLE) return known;
    Frame &f = frames_[static_cast<std::size_t>(current_frame_)];
    VkDescriptorSet set{};
    for (;;) {
        if (f.descriptor_pool >= f.descriptor_pools.size()) {
            VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024};
            auto info = vk::make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
            info.maxSets = 1024;
            info.poolSizeCount = 1;
            info.pPoolSizes = &size;
            VkDescriptorPool pool{};
            if (!vk::check(api_.vkCreateDescriptorPool(dev_, &info, nullptr, &pool), "vkCreateDescriptorPool")) return VK_NULL_HANDLE;
            f.descriptor_pools.push_back(pool);
        }
        auto alloc = vk::make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        alloc.descriptorPool = f.descriptor_pools[f.descriptor_pool];
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &set_layout_;
        if (api_.vkAllocateDescriptorSets(dev_, &alloc, &set) == VK_SUCCESS) break;
        ++f.descriptor_pool; // full: the next one
    }
    VkDescriptorImageInfo image{sampler, view, VK_IMAGE_LAYOUT_GENERAL};
    auto write = vk::make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    api_.vkUpdateDescriptorSets(dev_, 1, &write, 0, nullptr);
    descriptors_.add(view, sampler, set);
    return set;
}

// ---------------------------------------------------------------- command recording

bool VulkanBackend::begin_frame() {
    // The menu's HDR page changes it while the game runs.
    if (glow_ready_ && light_pipeline_ != VK_NULL_HANDLE) effects_share_ = hdr::effects_share(hdr::levels_now());
    const TimedScope timed_step(step_times_, kFrameStart);
    Frame &f = frames_[static_cast<std::size_t>(current_frame_)];
    if (f.submitted) {
        const TimedScope timed(step_times_, kWaitGpu);
        api_.vkWaitForFences(dev_, 1, &f.fence, VK_TRUE, UINT64_MAX);
        f.submitted = false;
    }
    const auto first_query = static_cast<std::uint32_t>(2 * current_frame_);
    if (f.timed != 0) {
        std::uint64_t ticks[2]{};
        if (api_.vkGetQueryPoolResults(dev_, timestamps_, first_query, 2, sizeof ticks, ticks, sizeof ticks[0],
                                       VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            if (gpu_times_.on) {
                const double took = gpu_times_.add(ticks[0], ticks[1], f.timed - 1);
                run_figures_.gpu_ms = std::max(run_figures_.gpu_ms, took / 1e6);
                run_figures_.action_gpu_ms = std::max(run_figures_.action_gpu_ms, took / 1e6);
            }
            if (load_on_) {
                const double begin = static_cast<double>(ticks[0] & gpu_times_.mask) * gpu_times_.ns_per_tick / 1e6;
                const double took = static_cast<double>((ticks[1] - ticks[0]) & gpu_times_.mask) * gpu_times_.ns_per_tick / 1e6;
                c_->shadow_load.frame(begin, begin + took, f.timed > 1);
            }
        }
        GpuStepTimes::Frame &m = step_frames_[static_cast<std::size_t>(current_frame_)];
        std::uint64_t marks[GpuStepTimes::kMarks]{};
        if (m.count != 0 && api_.vkGetQueryPoolResults(dev_, step_queries_, static_cast<std::uint32_t>(current_frame_) * GpuStepTimes::kMarks, m.count,
                                                       sizeof marks, marks, sizeof marks[0], VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            std::uint64_t before = step_end_ != 0 && ((step_end_ - ticks[0]) & gpu_times_.mask) < ((marks[0] - ticks[0]) & gpu_times_.mask) ? step_end_ : ticks[0];
            for (std::uint32_t i = 0; i < m.count; ++i) {
                gpu_steps_.ns[m.step[i]] += static_cast<double>((marks[i] - before) & gpu_times_.mask) * gpu_times_.ns_per_tick;
                before = marks[i];
            }
            step_end_ = before;
        }
        f.timed = 0;
    }
    api_.vkResetFences(dev_, 1, &f.fence);
    for (auto &g : f.garbage) g();
    f.garbage.clear();
    api_.vkResetCommandPool(dev_, f.pool, 0);
    for (VkDescriptorPool p : f.descriptor_pools) api_.vkResetDescriptorPool(dev_, p, 0);
    f.descriptor_pool = 0;
    descriptors_.clear();
    // Keep what the busiest recent frames needed, give back the rest: a chunk only after it went unused for a while,
    // since a flip's frame and an in-between picture's need different amounts and new memory is slow on some drivers.
    if (f.arena.chunks.size() > 1 && f.arena.total < (f.arena.chunks.size() - 1) * kArenaChunk / 2) {
        if (++f.arena.idle_frames > 240) {
            destroy_buffer(f.arena.chunks.back());
            f.arena.chunks.pop_back();
            f.arena.idle_frames = 0;
        }
    } else {
        f.arena.idle_frames = 0;
    }
    f.arena.chunk = 0;
    f.arena.used = 0;
    f.arena.total = 0;
    shadow_uniforms_[static_cast<std::size_t>(current_frame_)].used = 0;
    shadow_geometry_ = {};
    auto begin = vk::make<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    api_.vkBeginCommandBuffer(f.upload, &begin);
    api_.vkBeginCommandBuffer(f.main, &begin);
    f.timing = gpu_times_.on || (load_on_ && timestamps_ != VK_NULL_HANDLE);
    if (f.timing) {
        api_.vkCmdResetQueryPool(f.upload, timestamps_, first_query, 2);
        api_.vkCmdWriteTimestamp(f.upload, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timestamps_, first_query);
    }
    step_frames_[static_cast<std::size_t>(current_frame_)].count = 0;
    if (gpu_steps_.on) api_.vkCmdResetQueryPool(f.upload, step_queries_, static_cast<std::uint32_t>(current_frame_) * GpuStepTimes::kMarks, GpuStepTimes::kMarks);
    recording_ = true;
    gpu_step(kGpuUpload);
    draws_this_frame_ = 0;
    return true;
}

bool VulkanBackend::submit(bool wait, bool presenting, std::uint32_t image_index) {
    // A picture on the window does not need the game's batch being gathered (present() draws it before the flip's
    // picture); an in-between one in the middle of a list must leave it whole (see show), its dump too.
    if (!presenting && !showing_between_) draw_batch();
    end_pass();
    draw_masks(); // their vertices go with these commands
    cover_glow();
    Frame &f = frames_[static_cast<std::size_t>(current_frame_)];
    // The uploads recorded for this frame are done before anything of it reads them.
    barrier(f.upload);
    gpu_step(presenting ? kGpuPresent : kGpuDrawing);
    if (f.timing) {
        const auto last_query = static_cast<std::uint32_t>(2 * current_frame_ + 1);
        api_.vkCmdWriteTimestamp(f.main, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps_, last_query);
        f.timed = 1 + (presenting ? (showing_between_ ? 2 : 1) : 0);
    }
    api_.vkEndCommandBuffer(f.upload);
    api_.vkEndCommandBuffer(f.main);
    recording_ = false;
    VkCommandBuffer cmds[2] = {f.upload, f.main};
    auto info = vk::make<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    // The window's swapchain image is waited for and signals when drawn; a picture of its own needs neither.
    const VkSemaphore rendered = presenting ? target_->rendered(image_index) : VK_NULL_HANDLE;
    if (presenting) present_start_ = Clock::now();
    if (rendered != VK_NULL_HANDLE) {
        info.waitSemaphoreCount = 1;
        info.pWaitSemaphores = &f.acquired;
        info.pWaitDstStageMask = &wait_stage;
        info.signalSemaphoreCount = 1;
        info.pSignalSemaphores = &rendered;
    }
    info.commandBufferCount = 2;
    info.pCommandBuffers = cmds;
    VkResult r;
    {
        const TimedScope timed(step_times_, kSubmit);
        r = c_->submit(info, f.fence);
    }
    if (!vk::check(r, "vkQueueSubmit")) {
        failed_ = true;
        return false;
    }
    f.submitted = true;
    f.serial = ++serial_;
    if (presenting) {
        const TimedScope timed(step_times_, kPresent);
        // Only for the window itself: a player's picture in split screen goes to the compositor, which tells of its own.
        if (vk::present_late_hook != nullptr && rendered != VK_NULL_HANDLE) {
            const auto late = meant_at_ == Clock::time_point{} ? Clock::duration{} : Clock::now() - meant_at_;
            vk::present_late_hook(static_cast<std::uint64_t>(std::max<std::int64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(late).count(), 0)));
        }
        target_->meant(meant_at_);
        if (!target_->present(image_index)) failed_ = true;
    }
    if (wait) {
        const TimedScope timed(step_times_, kWaitGpu);
        api_.vkWaitForFences(dev_, 1, &f.fence, VK_TRUE, UINT64_MAX);
    }
    current_frame_ = (current_frame_ + 1) % kFrames;
    return begin_frame();
}

// Everything before it is done, and visible to everything after it: the GPU's next commands, and the CPU, which reads
// what was copied into a buffer once the frame's fence is signalled (a fence alone does not make it visible).
void VulkanBackend::barrier(VkCommandBuffer cmd) {
    auto b = vk::make<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_HOST_READ_BIT;
    api_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                              0, 1, &b, 0, nullptr, 0, nullptr);
}

void VulkanBackend::initialize_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect) {
    auto b = vk::make<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
    b.srcAccessMask = 0;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    api_.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                              nullptr, 1, &b);
}

void VulkanBackend::end_pass() {
    if (open_target_ == nullptr) return;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd); // what was drawn is read next (a texture, a copy, the screen)
    open_target_ = nullptr;
    bound_.valid = false;
}

void VulkanBackend::begin_pass(Target &target, bool soft) {
    if (open_target_ == &target && open_soft_ == soft) return;
    end_pass();
    auto info = vk::make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    info.renderPass = soft ? shadow_color_pass_ : target_pass_;
    info.framebuffer = soft ? target.color_only : target.framebuffer;
    info.renderArea = {{0, 0}, {target.color.width, target.color.height}};
    api_.vkCmdBeginRenderPass(frames_[static_cast<std::size_t>(current_frame_)].main, &info, VK_SUBPASS_CONTENTS_INLINE);
    open_target_ = &target;
    open_soft_ = soft;
}

// Dust, smoke and spray are flat sheets facing the camera: how big such a batch's are, in units of the world. 0: it is something else.
float VulkanBackend::particle_size(const Setup &setup, std::span<const GpuVertex> vertices) const {
    const PipelineKey &k = setup.pipeline;
    if (!soft_particles_ || setup.through || setup.clear || setup.skinned || !setup.textured || setup.widen != 1.0f ||
        setup.fire.kind != fire::Kind::None || setup.depth_line.pixels <= 0.0f) return 0.0f;
    if (k.blend == 0 || k.op != 0 || k.src != VK_BLEND_FACTOR_SRC_ALPHA || k.depth_test == 0 || k.depth_compare < 4u) return 0.0f;
    if (!shadow::Planner::facing_camera(vertices)) return 0.0f;
    float size = 0.0f;
    std::size_t triangles = 0;
    for (std::size_t i = 0; i + 3u <= vertices.size(); i += 3u, ++triangles) {
        const GpuVertex &a = vertices[i], &b = vertices[i + 1u], &c = vertices[i + 2u];
        const float wide = std::max({a.x, b.x, c.x}) - std::min({a.x, b.x, c.x}), high = std::max({a.y, b.y, c.y}) - std::min({a.y, b.y, c.y});
        size += std::max(wide, high) / std::max(a.inv_w, 1e-6f);
    }
    return size / (static_cast<float>(triangles) * setup.depth_line.pixels);
}

// The ground cuts such a sheet off in a straight line. A batch that writes no depth is drawn by draw_soft.frag instead, which fades it out
// before it gets there: over a little more than a particle's size at most, as the eye looks along the ground, and over 20 units of the
// world before what faces the eye (draw.glsl): a big cloud of smoke close to a monster would be all but gone, and only the fire in it
// left. False: as it is.
bool VulkanBackend::soften(Setup &setup, std::span<const GpuVertex> vertices) {
    setup.soft = false;
    if (!depth_sampled_ || setup.depth_line.scale == 0.0f || setup.target == nullptr || setup.pipeline.depth_write != 0) return false;
    const float size = particle_size(setup, vertices);
    if (!(size > 0.0f) || !make_color_pass() || color_framebuffer(*setup.target) == VK_NULL_HANDLE) return false;
    setup.constants.env[3] = setup.depth_line.scale;
    setup.constants.fog_color[3] = setup.depth_line.far_end;
    setup.constants.alpha[3] = std::bit_cast<std::int32_t>(1.0f / std::min(1.25f * size, soft_long_ ? 1000.0f : 20.0f));
    return setup.soft = true;
}

// The game cuts away what comes closer to the eye than some 30 units: with the camera inside a cloud, sheets as big as the screen were
// there in one picture and gone in the next. They fade out before it: over half their size, at most 80 units. The length of that fade; 0: none. A haze that the game hangs in front of the camera stays.
constexpr float kLens = 30.0f;
float VulkanBackend::lens_fade(const Setup &setup, std::span<const GpuVertex> vertices) const {
    const auto close = [](const GpuVertex &v) { return v.inv_w * 300.0f > 1.0f; }; // between two flips it may come closer than at them
    if (setup.pipeline.blend == 0 || setup.through || std::ranges::none_of(vertices, close)) return 0.0f;
    const float size = particle_size(setup, vertices);
    if (!(size > 0.0f) || (shadow_ != nullptr && shadow_->is_haze(shadow_batch(setup), vertices))) return 0.0f;
    return std::min(0.5f * size, 80.0f);
}

// `from`'s vertices are in the upload `to` already, which is not read back (it may be slow memory): their alpha again, faded.
static void fade_at_lens(std::span<const GpuVertex> from, GpuVertex *to, float over) {
    for (std::size_t i = 0; i < from.size(); ++i) {
        const float t = std::clamp((1.0f / std::max(from[i].inv_w, 1e-6f) - kLens) / over, 0.0f, 1.0f);
        if (t < 1.0f) to[i].color[3] = static_cast<std::uint8_t>(std::lround(static_cast<float>(from[i].color[3]) * t * t * (3.0f - 2.0f * t)));
    }
}

// ---------------------------------------------------------------- render targets

bool VulkanBackend::allocate_target(Target &rt, std::uint32_t height) {
    draw_batch();
    end_pass();
    const std::uint32_t s = static_cast<std::uint32_t>(scale_);
    const std::uint32_t w = rt.width * s, h = height * s;
    const std::uint32_t most = c_->properties.limits.maxImageDimension2D;
    if (w > most || h > most) return false; // a lower internal resolution has room for it (present, target_failed_)
    Image color, depth;
    if (!create_image(w, h, kColorFormat,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, color) ||
        !create_image(w, h, depth_format_,
                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT | (depth_sampled_ ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u),
                      VK_IMAGE_ASPECT_DEPTH_BIT, depth)) {
        destroy_image(color);
        return false;
    }
    VkImageView views[2] = {color.view, depth.view};
    auto fb = vk::make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
    fb.renderPass = target_pass_;
    fb.attachmentCount = 2;
    fb.pAttachments = views;
    fb.width = w;
    fb.height = h;
    fb.layers = 1;
    VkFramebuffer framebuffer{};
    if (!vk::check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &framebuffer), "vkCreateFramebuffer")) {
        destroy_image(color);
        destroy_image(depth);
        return false;
    }
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    initialize_layout(cmd, color.image, VK_IMAGE_ASPECT_COLOR_BIT);
    initialize_layout(cmd, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT);
    const VkClearColorValue black{};
    const VkClearDepthStencilValue far{1.0f, 0};
    const VkImageSubresourceRange color_range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkImageSubresourceRange depth_range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    api_.vkCmdClearColorImage(cmd, color.image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &color_range);
    api_.vkCmdClearDepthStencilImage(cmd, depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &depth_range);
    if (rt.framebuffer != VK_NULL_HANDLE) {
        // Keep what was drawn so far when a target grows.
        barrier(cmd);
        const std::uint32_t old_h = std::min(rt.color.height, h);
        VkImageCopy copy{};
        copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.dstSubresource = copy.srcSubresource;
        copy.extent = {w, old_h, 1};
        api_.vkCmdCopyImage(cmd, rt.color.image, VK_IMAGE_LAYOUT_GENERAL, color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        copy.srcSubresource.aspectMask = copy.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        api_.vkCmdCopyImage(cmd, rt.depth.image, VK_IMAGE_LAYOUT_GENERAL, depth.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        destroy_target(rt);
    }
    barrier(cmd);
    rt.color = color;
    rt.depth = depth;
    rt.framebuffer = framebuffer;
    rt.height = height;
    return true;
}

void VulkanBackend::destroy_target(Target &rt) {
    if (open_target_ == &rt) end_pass();
    drop_glow(rt);
    drop_masks(rt);
    drop_framebuffer(rt.glow_fb);
    discard_image(rt.glow);
    drop_framebuffer(rt.color_only);
    if (rt.framebuffer != VK_NULL_HANDLE) {
        const VkFramebuffer fb = rt.framebuffer;
        frames_[static_cast<std::size_t>(current_frame_)].garbage.push_back([this, fb] { api_.vkDestroyFramebuffer(dev_, fb, nullptr); });
        rt.framebuffer = VK_NULL_HANDLE;
    }
    discard_image(rt.color);
    discard_image(rt.depth);
}

VulkanBackend::Target &VulkanBackend::target_for(std::uint32_t address, std::uint32_t stride, std::uint32_t format,
                                                 std::uint32_t needed_height) {
    stride = std::clamp<std::uint32_t>(stride, 1u, 1024u);
    needed_height = std::clamp<std::uint32_t>(needed_height, 1u, 1024u);
    auto it = targets_.find(address);
    if (it != targets_.end() && (it->second.stride != stride || it->second.format != format)) {
        draw_batch();
        if (current_ == &it->second) current_ = nullptr;
        destroy_target(it->second);
        targets_.erase(it);
        it = targets_.end();
    }
    if (it == targets_.end()) {
        Target rt;
        rt.address = address;
        rt.stride = stride;
        rt.width = stride;
        rt.format = format;
        it = targets_.emplace(address, rt).first;
        if (!allocate_target(it->second, std::max(needed_height, stride >= 480u ? 272u : std::min(stride, 512u)))) failed_ = target_failed_ = true;
        // Bound the number of live targets: drop the least recently used ones.
        while (targets_.size() > kMaxTargets) {
            auto victim = targets_.end();
            for (auto i = targets_.begin(); i != targets_.end(); ++i) {
                if (i != it && (victim == targets_.end() || i->second.last_use < victim->second.last_use)) victim = i;
            }
            if (victim == targets_.end()) break;
            draw_batch();
            if (current_ == &victim->second) current_ = nullptr;
            destroy_target(victim->second);
            targets_.erase(victim);
        }
    } else if (needed_height > it->second.height) {
        if (!allocate_target(it->second, needed_height)) failed_ = target_failed_ = true;
    }
    it->second.last_use = frame_;
    return it->second;
}

VulkanBackend::Target *VulkanBackend::find_target(std::uint32_t vram_offset, bool drawn_only) {
    Target *best = nullptr;
    for (auto &[address, rt] : targets_) {
        if (vram_offset >= rt.address && vram_offset < rt.end() && (!drawn_only || rt.last_draw != 0)) {
            if (best == nullptr || rt.last_draw > best->last_draw) best = &rt;
        }
    }
    return best;
}

// A copy of a whole target (for a draw that samples the target it draws into, or a copy within one target).
const VulkanBackend::Image *VulkanBackend::copy_of(Target &rt) {
    draw_batch();
    end_pass();
    if (copy_image_.width != rt.color.width || copy_image_.height != rt.color.height) {
        discard_image(copy_image_);
        if (!create_image(rt.color.width, rt.color.height, kColorFormat,
                          VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, copy_image_)) {
            return nullptr;
        }
        initialize_layout(frames_[static_cast<std::size_t>(current_frame_)].main, copy_image_.image, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = copy.srcSubresource;
    copy.extent = {rt.color.width, rt.color.height, 1};
    api_.vkCmdCopyImage(cmd, rt.color.image, VK_IMAGE_LAYOUT_GENERAL, copy_image_.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    barrier(cmd);
    return &copy_image_;
}

// ---------------------------------------------------------------- textures

VkImageView VulkanBackend::texture_for(const gpu::Ge &ge, float uv_xform[4]) {
    tex_mips_ = false;
    tex_backdrop_ = Backdrop::none;
    tex_filter_ = 0;
    tex_hd_text_ = false;
    tex_holes_ = -1.0f;
    tex_hash_ = 0;
    tex_zone_ = -1;
    tex_fire_ = fire::Kind::None;
    seen_v_ = nullptr;
    replacer_->open_when_made();
    // The player chose another pack, as below.
    if (replacer_->use(live_->texture_pack_used.load(std::memory_order_relaxed)) && pack_on_) {
        drop_textures();
        replacer_->loader()->clear();
    }
    // The player turned the pack on or off: every texture is uploaded again, as the game's or as the pack's.
    if (const bool want = replacer_->pack() != nullptr && live_->texture_pack.load(std::memory_order_relaxed); want != pack_on_) {
        pack_on_ = want;
        drop_textures();
        if (!pack_on_) replacer_->loader()->clear();
    }
    // The player turned the pack's mipmaps on or off: its images are uploaded again, with or without them.
    static const bool env_mips = std::getenv("MHF_TEXTURE_PACK_MIPMAPS") != nullptr;
    if (const bool want = env_mips || live_->texture_pack_mipmaps.load(std::memory_order_relaxed); pack_on_ && want != pack_mips_) {
        pack_mips_ = want;
        drop_textures();
        std::fprintf(stderr, "[vulkan] texture pack mipmaps %s\n", pack_mips_ ? "made" : "the pack's own");
    }
    const bool packs_on = pack_on_ || replacer_->builtin() != nullptr; // something may replace this texture
    const auto info = ge.texture_info();
    tex_width_ = static_cast<float>(info.width);
    tex_height_ = static_cast<float>(info.height);
    uv_xform[0] = 1.0f;
    uv_xform[1] = 1.0f;
    uv_xform[2] = 0.0f;
    uv_xform[3] = 0.0f;
    const bool indexed = info.format >= 4 && info.format <= 7;
    // A texture inside a framebuffer the GE has drawn: sample the render target itself.
    if ((info.address & 0x0F000000u) == 0x04000000u && !indexed) {
        if (Target *rt = find_target(info.address & 0x001FFFFFu, true)) {
            const std::uint32_t offset_pixels = ((info.address & 0x001FFFFFu) - rt->address) / rt->bytes_per_pixel();
            const float ox = static_cast<float>(offset_pixels % rt->stride), oy = static_cast<float>(offset_pixels / rt->stride);
            uv_xform[0] = tex_width_ / static_cast<float>(rt->width);
            uv_xform[1] = tex_height_ / static_cast<float>(rt->height);
            uv_xform[2] = ox / static_cast<float>(rt->width);
            uv_xform[3] = oy / static_cast<float>(rt->height);
            if (rt != current_) {
                if (open_target_ == rt) end_pass();
                texture_target_ = rt->address + 1u;
                return rt->color.view;
            }
            const Image *copy = copy_of(*rt); // reading the target being drawn: sample a copy
            texture_self_sampled_ = true;
            return copy != nullptr ? copy->view : fallback_texture_.view;
        }
    }
    // Decoded textures, cached by parameters and checked against their content once per frame.
    std::uint64_t key = info.address;
    key = key * 1315423911u ^ (static_cast<std::uint64_t>(info.format) << 40u) ^ (static_cast<std::uint64_t>(info.width) << 20u) ^
          info.height ^ (static_cast<std::uint64_t>(info.stride) << 48u) ^ (info.swizzled ? 0x8000000000000000ull : 0u);
    if (indexed) key ^= static_cast<std::uint64_t>(ge.reg(kClutFormat)) * 0x9E3779B97F4A7C15ull;
    // The same 4- or 8-bit texture drawn with several palettes in a frame (as the OpenGL renderer does it): one entry per
    // palette, so that it is not hashed and decoded again at every change of palette. A page of HD text is drawn again
    // in place for each palette (draw_hd_text), so it has one entry.
    const std::uint64_t palette = hd_text_->is_page(info.address) ? 0 : ge.palette_hash();
    key ^= palette * 0xC2B2AE3D27D4EB4Full;
    CachedTexture &t = textures_[key];
    t.last_use = frame_;
    // A page of HD text is drawn from its page's image, which is made again at another size and goes when the page
    // is not drawn for a long while: then the page is drawn again.
    if (t.shown == kHdTextImage) {
        const auto page = hd_images_.find(info.address & 0x1FFFFFFFu);
        t.view = page != hd_images_.end() ? page->second.view : VK_NULL_HANDLE;
    }
    const bool stale = t.view == VK_NULL_HANDLE || t.checked_frame != frame_ || (indexed && t.checked_clut != ge.clut_generation());
    bool decoded = false; // this texture is in pixels_: what looks at its texels below does not decode it again
    if (stale) {
        std::optional<gpu::LateFlips::Scope> checking(std::in_place, gpu::LateFlips::kTextureChecks);
        // With the palette in the key only the bytes can have changed; 16- and 32-bit indices go by all of it, and so
        // does a pack's key (it can go by the rest of the palette's memory too).
        const std::uint64_t hash = (palette != 0 && !pack_on_) || !indexed ? ge.texel_checksum() : ge.texture_hash();
        // The projected shadows' lists go by the hash the OpenGL renderer keys its textures by.
        if (live_->shadow.load(std::memory_order_relaxed) || effects_share_ > 0.0f || !shows_display(hud_.display())) { // or the display's signs, or what glows
            const std::uint64_t shadow_hash = (palette != 0 && !pack_on_) || !indexed ? ge.texture_hash() : hash;
            if (shadow_hash != t.shadow_hash) t.holes = -1.0f; // the content changed: counted again below
            t.shadow_hash = shadow_hash;
        }
        checking.reset();
        t.checked_frame = frame_;
        t.checked_clut = ge.clut_generation();
        // A 512-tall texture drawn lower than before has another pack key; a text page drawn before a glyph sheet
        // arrived is drawn again with it.
        const bool rekey = packs_on && info.height == 512 && t.max_seen_v != t.keyed_max_v;
        const bool hd_outdated = t.shown == kHdTextImage && hd_text_->outdated(info.address, frame_);
        if (t.view == VK_NULL_HANDLE || hash != t.hash || rekey || hd_outdated) {
            const gpu::LateFlips::Scope timed(gpu::LateFlips::kTextures);
            t.fire_known = false;
            t.hash = hash;
            t.backdrop = backdrop_of(ge, info, live_->backdrops, hud_.logging());
            t.keyed_max_v = t.max_seen_v;
            std::shared_ptr<const textures::Image> image;
            bool kept = false;
            if (packs_on) {
                look_up_pack(ge, info, t);
                if (!t.pending.empty() && pack_images_.count(t.pending) != 0) {
                    use_pack_image(t, t.pending); // on the GPU already: no decoding, no upload
                    t.pending.clear();
                    kept = true;
                } else if (!t.pending.empty() && (pack_uploads_ >= kPackUploadsPerFlip ||
                                                  replacer_->loader()->get(t.pending, t.pending_files, image) != textures::Loader::State::Ready)) {
                    image.reset();
                }
            }
            if (image) {
                kept = upload_pack_image(t, t.pending, *image);
                replacer_->loader()->forget(t.pending);
                t.pending.clear();
            }
            // The game's own texture: until the pack's image is decoded, or for good.
            if (!kept && !upload_game_texture(ge, info, t, decoded)) {
                textures_.erase(key);
                return fallback_texture_.view;
            }
        }
    }
    // The pack's image arrived (the loader moves on only when one finished): it takes the game's texture's place.
    if (!t.pending.empty() && packs_on && replacer_->loader()->generation() != t.pending_generation && pack_uploads_ < kPackUploadsPerFlip) {
        t.pending_generation = replacer_->loader()->generation();
        std::shared_ptr<const textures::Image> image;
        const auto state = pack_images_.count(t.pending) != 0 ? textures::Loader::State::Ready
                                                              : replacer_->loader()->get(t.pending, t.pending_files, image);
        if (state == textures::Loader::State::Ready) {
            const gpu::LateFlips::Scope timed(gpu::LateFlips::kPackTextures);
            if (image) upload_pack_image(t, t.pending, *image);
            else use_pack_image(t, t.pending); // another texture brought it to the GPU meanwhile
            replacer_->loader()->forget(t.pending);
            t.pending.clear();
        } else if (state == textures::Loader::State::Failed) {
            t.pending.clear(); // the game's texture stays
        }
    }
    // The part of the texture the pack's image covers: not before it is there, while the game's own is drawn.
    const bool from_pack = !t.shown.empty() && t.shown != kHdTextImage;
    uv_xform[0] = from_pack ? t.uv_scale[0] : 1.0f;
    uv_xform[1] = from_pack ? t.uv_scale[1] : 1.0f;
    tex_mips_ = t.mips;
    tex_backdrop_ = t.backdrop;
    tex_filter_ = t.filter;
    tex_hd_text_ = t.shown == kHdTextImage || t.shown.starts_with(textures::kBuiltinImage);
    if (packs_on && info.height == 512) seen_v_ = &t.max_seen_v;
    if (t.holes < 0.0f && live_->shadow.load(std::memory_order_relaxed)) {
        const gpu::LateFlips::Scope timed(gpu::LateFlips::kTextureLooks);
        const shadow::TextureLook look = shadow_->look_at_texture(ge, info, t.max_seen_v, pixels_, decoded);
        decoded = decoded || info.format != 0; // (a 5650 one is not decoded for it)
        t.holes = look.holes;
        t.zone = look.zone;
    }
    if (fire_level_ != fire::kOriginal) {
        if (!t.fire_known) {
            t.fire_known = true;
            t.fire = fire::Kind::None;
            if (fire::may_be_fire(info.format, info.width, info.height)) {
                const gpu::LateFlips::Scope timed(gpu::LateFlips::kTextureLooks);
                if (!decoded) {
                    pixels_.resize(static_cast<std::size_t>(info.width) * info.height);
                    ge.decode_texture(pixels_.data());
                }
                t.fire = fire::kind_of(fire::picture_hash(pixels_));
            }
        }
        tex_fire_ = t.fire; // by the game's own picture, whatever a texture pack shows for it
    }
    tex_holes_ = t.holes;
    tex_hash_ = t.shadow_hash;
    tex_zone_ = t.zone;
    return t.view;
}

// The game's own texture in a new image of the entry's (the draws recorded so far still read the old one), or, for a
// page of text, its HD page. False when there is no memory for it. `decoded`: whether it is in pixels_ (before, and after).
bool VulkanBackend::upload_game_texture(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, CachedTexture &t, bool &decoded) {
    // A text page, a dump and the shadows' look at a new texture (texture_for) need the texels here; any other texture is
    // decoded straight into the upload.
    const bool looked_at = t.holes < 0.0f && info.format != 0 && live_->shadow.load(std::memory_order_relaxed);
    const bool on_cpu = info.format == 4 || replacer_->dumping() || looked_at;
    if (on_cpu) {
        pixels_.resize(static_cast<std::size_t>(info.width) * info.height);
        ge.decode_texture(pixels_.data());
        decoded = true;
        if (replacer_->dumping()) replacer_->dump(ge, info, pixels_.data());
        if (const VkImageView hd = draw_hd_text(ge, info); hd != VK_NULL_HANDLE) {
            release_texture(t);
            t.view = hd;
            t.shown = kHdTextImage;
            t.mips = true;
            return true;
        }
    }
    release_texture(t);
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(info.width) * info.height * 4u;
    const Slice upload = allocate(bytes, 16);
    if (upload.data == nullptr ||
        !create_image(info.width, info.height, kColorFormat,
                      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, // (sharpness_overlay reads one)
                      VK_IMAGE_ASPECT_COLOR_BIT, t.image)) {
        return false;
    }
    if (on_cpu) std::memcpy(upload.data, pixels_.data(), bytes);
    else ge.decode_texture(reinterpret_cast<std::uint32_t *>(upload.data));
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].upload;
    initialize_layout(cmd, t.image.image, VK_IMAGE_ASPECT_COLOR_BIT);
    VkBufferImageCopy copy{};
    copy.bufferOffset = upload.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {info.width, info.height, 1};
    api_.vkCmdCopyBufferToImage(cmd, upload.buffer, t.image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    t.view = t.image.view;
    t.mips = false;
    return true;
}

// ---------------------------------------------------------------- texture packs and HD text

void VulkanBackend::look_up_pack(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, CachedTexture &t) {
    const gpu::LateFlips::Scope timed(gpu::LateFlips::kPackLookups);
    textures::Replacement found;
    replacer_->look_up(ge, info, t.max_seen_v, pack_on_, found);
    t.pending = std::move(found.image);
    t.pending_files = std::move(found.files);
    t.pending_generation = ~0ull;
    t.filter = found.filter;
    t.uv_scale[0] = found.uv_scale[0];
    t.uv_scale[1] = found.uv_scale[1];
}

// The entry lets go of what it drew: its own image is discarded (kept a few flips when a recorded batch may draw with
// it); a pack image's or an HD page's stays with the image.
void VulkanBackend::release_texture(CachedTexture &t) {
    discard_image(t.image);
    t.view = VK_NULL_HANDLE;
    t.shown.clear();
    t.mips = false;
}

void VulkanBackend::use_pack_image(CachedTexture &t, const std::string &name) {
    PackImage &image = pack_images_.at(name);
    if (t.shown != name) release_texture(t);
    t.view = image.image.view;
    t.shown = name;
    t.mips = true;
    image.last_use = frame_;
    ++pack_reused_;
}

VulkanBackend::Slice VulkanBackend::staging(VkDeviceSize bytes) {
    if (bytes <= kArenaChunk / 2) return allocate(bytes, 16);
    Buffer own;
    if (!create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, own)) return {};
    frames_[static_cast<std::size_t>(current_frame_)].garbage.push_back([this, own]() mutable { destroy_buffer(own); });
    return {own.buffer, 0, own.mapped};
}

// Puts a decoded image on the GPU, once, with the mip levels it brings, and draws the entry with it. The pack's own mip
// levels only, as PPSSPP and the OpenGL renderer: an image without them is sampled at full size (with anisotropic
// filtering). With the player's mipmaps setting (or MHF_TEXTURE_PACK_MIPMAPS=1) the levels are made here instead; the
// built-in images always get them (the HD text is drawn much smaller than its image). False when there is no memory
// for it (the game's texture is drawn).
bool VulkanBackend::upload_pack_image(CachedTexture &t, const std::string &name, const textures::Image &image) {
    if (pack_images_.count(name) == 0) {
        // The levels the file has, while each is the size it should be.
        std::uint32_t given = 0;
        for (const auto &level : image.levels) {
            const std::size_t w = std::max(1u, image.width >> given), h = std::max(1u, image.height >> given);
            if (level.size() < w * h * 4u || given >= 16u) break;
            ++given;
        }
        if (given == 0 || image.width == 0 || image.height == 0) return false;
        const bool made = (pack_mips_ || name.starts_with(textures::kBuiltinImage)) && given == 1;
        PackImage p;
        if (!create_image(image.width, image.height, kColorFormat,
                          VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, p.image, made ? full_mip_chain(image.width, image.height) : given)) {
            return false;
        }
        VkDeviceSize bytes = 0;
        for (std::uint32_t level = 0; level < given; ++level) {
            bytes += VkDeviceSize(std::max(1u, image.width >> level)) * std::max(1u, image.height >> level) * 4u;
        }
        const Slice upload = staging(bytes);
        if (upload.data == nullptr) {
            destroy_image(p.image);
            return false;
        }
        VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].upload;
        initialize_layout(cmd, p.image.image, VK_IMAGE_ASPECT_COLOR_BIT);
        std::vector<VkBufferImageCopy> copies(given);
        VkDeviceSize at = 0;
        for (std::uint32_t level = 0; level < given; ++level) {
            const std::uint32_t w = std::max(1u, image.width >> level), h = std::max(1u, image.height >> level);
            std::memcpy(upload.data + at, image.levels[level].data(), std::size_t(w) * h * 4u);
            copies[level].bufferOffset = upload.offset + at;
            copies[level].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
            copies[level].imageExtent = {w, h, 1};
            at += VkDeviceSize(w) * h * 4u;
        }
        api_.vkCmdCopyBufferToImage(cmd, upload.buffer, p.image.image, VK_IMAGE_LAYOUT_GENERAL, given, copies.data());
        if (made) make_mips(cmd, p.image, 0, 0, image.width, image.height);
        p.bytes = std::size_t(image.width) * image.height * 4u * (made || given > 1 ? 4u : 3u) / 3u;
        p.last_use = frame_;
        pack_bytes_ += p.bytes;
        pack_images_.emplace(name, p);
        ++pack_replaced_;
        ++pack_uploads_;
    }
    use_pack_image(t, name);
    --pack_reused_; // counted as an upload, not a reuse
    return true;
}

// Each level from the one before it, linearly filtered, where `x, y, w, h` changed (all of a level whose size is odd).
// The image stays in the GENERAL layout; a barrier between levels orders each read after the write before it.
void VulkanBackend::make_mips(VkCommandBuffer cmd, const Image &image, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    std::uint32_t x0 = x, y0 = y, x1 = x + w, y1 = y + h; // the changed part of the level before
    for (std::uint32_t level = 1; level < image.levels; ++level) {
        barrier(cmd);
        const std::uint32_t sw = std::max(1u, image.width >> (level - 1u)), sh = std::max(1u, image.height >> (level - 1u));
        const std::uint32_t dw = std::max(1u, image.width >> level), dh = std::max(1u, image.height >> level);
        std::uint32_t dx0 = x0 / 2u, dy0 = y0 / 2u, dx1 = std::min(dw, (x1 + 1u) / 2u), dy1 = std::min(dh, (y1 + 1u) / 2u);
        std::uint32_t sx0 = dx0 * 2u, sy0 = dy0 * 2u, sx1 = std::min(sw, dx1 * 2u), sy1 = std::min(sh, dy1 * 2u);
        if (sw != dw * 2u) { // odd, or already 1 wide: the whole width
            dx0 = sx0 = 0;
            dx1 = dw;
            sx1 = sw;
        }
        if (sh != dh * 2u) {
            dy0 = sy0 = 0;
            dy1 = dh;
            sy1 = sh;
        }
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1u, 0, 1};
        blit.srcOffsets[0] = {static_cast<std::int32_t>(sx0), static_cast<std::int32_t>(sy0), 0};
        blit.srcOffsets[1] = {static_cast<std::int32_t>(sx1), static_cast<std::int32_t>(sy1), 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        blit.dstOffsets[0] = {static_cast<std::int32_t>(dx0), static_cast<std::int32_t>(dy0), 0};
        blit.dstOffsets[1] = {static_cast<std::int32_t>(dx1), static_cast<std::int32_t>(dy1), 1};
        api_.vkCmdBlitImage(cmd, image.image, VK_IMAGE_LAYOUT_GENERAL, image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
        x0 = dx0;
        y0 = dy0;
        x1 = dx1;
        y1 = dy1;
    }
    barrier(cmd);
}

// The current texture's page of text drawn at font_glyphs::kScale times its size (hd_text.hpp) into its image, where it
// changed, with its mip levels. The image is changed in place, in the drawing's own commands between two render
// passes: what was drawn before reads the page as it was, what is drawn after as it is (as the OpenGL renderer's
// texture is). VK_NULL_HANDLE: not a text page.
VkImageView VulkanBackend::draw_hd_text(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info) {
    const std::uint32_t address = info.address & 0x1FFFFFFFu;
    const auto known = hd_images_.find(address);
    const gpu::LateFlips::Scope timed(gpu::LateFlips::kHdText);
    HdText::Update update;
    const std::filesystem::path *pack_folder = pack_on_ ? &replacer_->pack()->folder() : nullptr;
    if (!hd_text_->draw(ge, info, pixels_, pack_folder, frame_, known == hd_images_.end(), update, false)) return VK_NULL_HANDLE;
    Image &image = hd_images_[address];
    if (update.width <= 0 || update.height <= 0) return image.view; // the same page
    const HdText::Page &page = *update.page;
    const auto hw = static_cast<std::uint32_t>(page.width * font_glyphs::kScale), hh = static_cast<std::uint32_t>(page.height * font_glyphs::kScale);
    const auto x = static_cast<std::uint32_t>(update.x), w = static_cast<std::uint32_t>(update.width);
    const auto y = static_cast<std::uint32_t>(update.used_y), h = static_cast<std::uint32_t>(update.used_end - update.used_y);
    end_pass();
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    if (image.image == VK_NULL_HANDLE || image.width != hw || image.height != hh) {
        discard_image(image);
        if (!create_image(hw, hh, kColorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, image, full_mip_chain(hw, hh))) {
            hd_images_.erase(address);
            return VK_NULL_HANDLE;
        }
        initialize_layout(cmd, image.image, VK_IMAGE_ASPECT_COLOR_BIT);
    } else {
        barrier(cmd); // the draws before it read the page before it changes
    }
    // A whole page is the background but for its used rows: only those are uploaded.
    if (update.whole) {
        VkClearColorValue background{};
        for (std::uint32_t i = 0; i < 4; ++i) background.float32[i] = static_cast<float>(update.background >> (i * 8u) & 0xFFu) / 255.0f;
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        api_.vkCmdClearColorImage(cmd, image.image, VK_IMAGE_LAYOUT_GENERAL, &background, 1, &all);
        barrier(cmd);
    }
    const Slice upload = h != 0 ? staging(VkDeviceSize(w) * h * 4u) : Slice{};
    if (h != 0 && upload.data == nullptr) return image.view;
    for (std::uint32_t row = 0; row < h; ++row) {
        std::memcpy(upload.data + std::size_t(row) * w * 4u, page.pixels.get() + std::size_t(y + row) * hw + x, std::size_t(w) * 4u);
    }
    VkBufferImageCopy copy{};
    copy.bufferOffset = upload.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {static_cast<std::int32_t>(x), static_cast<std::int32_t>(y), 0};
    copy.imageExtent = {w, h, 1};
    if (h != 0) api_.vkCmdCopyBufferToImage(cmd, upload.buffer, image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    if (update.whole) make_mips(cmd, image, 0, 0, hw, hh);
    else make_mips(cmd, image, x, y, w, h);
    const VkImageView drawn = image.view;
    // Pages not drawn for a long while (another screen's) give their memory back.
    for (const std::uint32_t gone : hd_text_->trim(frame_, address)) {
        if (const auto it = hd_images_.find(gone); it != hd_images_.end()) {
            discard_image(it->second);
            hd_images_.erase(it);
        }
    }
    return drawn;
}

// Every cached texture uploaded again at its next use (the pack was turned on or off, or its mipmaps).
void VulkanBackend::drop_textures() {
    for (auto &[key, t] : textures_) release_texture(t);
    textures_.clear();
    for (auto &[name, p] : pack_images_) discard_image(p.image);
    pack_images_.clear();
    pack_bytes_ = 0;
    seen_v_ = nullptr;
}

void VulkanBackend::log_memory() const {
    const auto kept = [](const std::vector<TapeEntry> &entries) { // what the entries' lists have room for, used or not
        std::size_t bytes = entries.capacity() * sizeof(TapeEntry);
        for (const TapeEntry &e : entries) {
            bytes += e.vertices.capacity() * sizeof(GpuVertex) + e.origins.capacity() * sizeof(Origin) + e.raw.capacity() * sizeof(RawTriangle);
        }
        return static_cast<double>(bytes) / 1048576.0;
    };
    const double decoded = replacer_ && replacer_->loader() != nullptr ? static_cast<double>(replacer_->loader()->ready_bytes()) / 1048576.0 : 0.0;
    std::fprintf(stderr,
                 "[vulkan] memory: spare lists %.1f MiB (%zu), lists in use %.1f MiB (%zu), pack images %.1f MiB (%zu), decoded %.1f MiB, "
                 "textures %zu, retired %zu\n",
                 kept(spare_.entries()), spare_.entries().size(), kept(tape_) + kept(previous_) + kept(mine_) + kept(flip_.before),
                 tape_.size() + previous_.size() + mine_.size() + flip_.before.size(), static_cast<double>(pack_bytes_) / 1048576.0,
                 pack_images_.size(), decoded, textures_.size(), retired_.size());
}

// Pack images go when nothing drew with them for a while, or, past the budget, those drawn least recently (not in this
// flip or the one before); the cached textures drawn with them are made again, as the game's first, when next drawn.
void VulkanBackend::trim_pack_memory() {
    static const bool log = std::getenv("MHF_VK_MEM") != nullptr;
    if (log && frame_ % 300u == 0) log_memory();
    const bool over = pack_bytes_ > pack_budget_;
    if (!over && (frame_ & 255u) != 0) return;
    for (const auto &[key, t] : textures_) { // an image is in use while a cached texture draws with it
        if (!t.shown.empty()) {
            if (const auto it = pack_images_.find(t.shown); it != pack_images_.end()) it->second.last_use = std::max(it->second.last_use, t.last_use);
        }
    }
    std::vector<std::pair<std::uint64_t, std::string>> by_age;
    for (const auto &[name, image] : pack_images_) {
        if (image.last_use + 600 < frame_ || (over && image.last_use + 1 < frame_)) by_age.emplace_back(image.last_use, name);
    }
    std::sort(by_age.begin(), by_age.end());
    const std::size_t goal = pack_budget_ / 10u * 9u;
    std::set<std::string> gone;
    for (const auto &[use, name] : by_age) {
        if (use + 600 >= frame_ && pack_bytes_ <= goal) break;
        const auto it = pack_images_.find(name);
        pack_bytes_ -= std::min(pack_bytes_, it->second.bytes);
        discard_image(it->second.image);
        pack_images_.erase(it);
        gone.insert(name);
    }
    if (gone.empty()) return;
    seen_v_ = nullptr;
    for (auto i = textures_.begin(); i != textures_.end();) {
        if (gone.count(i->second.shown) != 0) i = textures_.erase(i);
        else ++i;
    }
}

// The sampler for `bits`: one of the eight made at the start, or, with mip levels, one made when first asked for.
VkSampler VulkanBackend::sampler_for(std::uint32_t bits) {
    if (bits < samplers_.size()) return samplers_[bits];
    if (const auto it = mip_samplers_.find(bits); it != mip_samplers_.end()) return it->second;
    auto s = vk::make<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
    s.magFilter = s.minFilter = (bits & 1u) != 0 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.mipmapMode = (bits & kSamplerMipBlend) != 0 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    s.addressModeU = (bits & 2u) != 0 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    s.addressModeV = (bits & 4u) != 0 ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    s.maxLod = (bits & kSamplerMips) != 0 ? VK_LOD_CLAMP_NONE : 0.0f;
    const auto level = static_cast<float>(bits >> kSamplerAnisotropyShift);
    if (level > 1.0f && anisotropy_ > 1.0f) {
        s.anisotropyEnable = VK_TRUE;
        s.maxAnisotropy = std::min(level, anisotropy_);
    }
    VkSampler sampler{};
    if (!vk::check(api_.vkCreateSampler(dev_, &s, nullptr, &sampler), "vkCreateSampler")) return samplers_[bits & 7u];
    mip_samplers_.emplace(bits, sampler);
    return sampler;
}

// The sampler's bits for a texture sampled so (resolve_texture_sampling): with mip levels, blended between them and
// anisotropic at the player's level unless strict Nearest filtering is on, as the OpenGL renderer sets its textures.
std::uint32_t VulkanBackend::sampler_bits(const TextureSampling &sampling, bool clamp_s, bool clamp_t, bool mips) const {
    std::uint32_t bits = (sampling.linear ? 1u : 0u) | (clamp_s ? 2u : 0u) | (clamp_t ? 4u : 0u);
    if (!mips) return bits;
    bits |= kSamplerMips | (sampling.mip_linear_blend ? kSamplerMipBlend : 0u);
    if (sampling.anisotropy && anisotropy_ > 1.0f) {
        const int level = std::clamp(live_->texture_pack_anisotropy.load(std::memory_order_relaxed), 1, static_cast<int>(anisotropy_));
        bits |= static_cast<std::uint32_t>(level) << kSamplerAnisotropyShift;
    }
    return bits;
}

// ---------------------------------------------------------------- state

void VulkanBackend::prepare(const gpu::Ge &ge) {
    // After an error (a failed submit) the command buffers are not recording any more: nothing is recorded into them, and
    // draw_batch drops the vertices.
    if (failed_) return;
    if (have_state_ && prepared_serial_ == draw_serial_) return; // the same draw: the same state
    prepared_serial_ = draw_serial_;
    DrawKey key{};
    for (std::size_t i = 0; i < kStateRegs.size(); ++i) key[i] = ge.reg(kStateRegs[i]);
    key[kStateRegs.size()] = static_cast<std::uint32_t>(ge.clut_generation());
    key[kStateRegs.size() + 1] = ge.reg(kMaskAlpha);
    if (have_state_ && key == state_key_ && current_ != nullptr) {
        if (tex_fire_ != fire::Kind::None) note_fire(ge);
        return;
    }
    draw_batch();
    if (pacing_.active) tick_mid_list();
    state_key_ = key;
    apply_state(ge);
    have_state_ = true;
    if (tex_fire_ != fire::Kind::None) note_fire(ge);
}

// Which fire the draw of a fire's texture is part of (fire.hpp), and what it shows of it. Another fire, or the same one drawn
// otherwise, is another batch.
void VulkanBackend::note_fire(const gpu::Ge &ge) {
    const auto &key = setup_.key;
    const bool added = (key_reg(key, kAlphaBlendEnable) & 1u) != 0 && (key_reg(key, kBlendMode) & 0xFFFu) == 0x0A2u && // as light: s.a * s + d
                       (key_reg(key, kBlendFixedB) & 0xFFFFFFu) == 0xFFFFFFu && (key_reg(key, kTexFunc) & 0x107u) == 0x100u;
    fire::Shown shown;
    if (added && !setup_.through && !setup_.clear) {
        const std::uint32_t value = tex_fire_ == fire::Kind::Light ? ge.reg(kMaterialAlpha) & 0xFFu : ge.reg(kTexOffsetU) * 31u + ge.reg(kTexOffsetV);
        shown = fires_.note(tex_fire_, draw_eye_, value, frame_);
        shown.level = static_cast<std::uint8_t>(fire_level_);
        shown.cell[0] = gpu::float24(ge.reg(kTexOffsetU));
        shown.cell[1] = gpu::float24(ge.reg(kTexOffsetV));
        if (shown.kind == fire::Kind::Flames) {
            fire_view_ = draw_view_;
            if (shown.level >= fire::kFlames) fire_setup();
        }
    }
    if (!batch_.empty() && (shown.seed != setup_.fire.seed || shown.kind != setup_.fire.kind || shown.cell[0] != setup_.fire.cell[0] || shown.cell[1] != setup_.fire.cell[1])) draw_batch();
    setup_.fire = shown;
}

void VulkanBackend::apply_state(const gpu::Ge &ge) {
    const auto R = [&](std::uint32_t reg) { return ge.reg(reg); };
    Setup s;
    const std::uint32_t fb = R(kFramebufPtr) & 0x1FFFF0u;
    const std::uint32_t stride = R(kFramebufWidth) & 0x7FCu;
    const std::uint32_t format = R(kFramebufPixFormat) & 3u;
    const std::uint32_t sx1 = R(kScissor1) & 0x3FFu, sy1 = (R(kScissor1) >> 10u) & 0x3FFu;
    const std::uint32_t sx2 = R(kScissor2) & 0x3FFu, sy2 = (R(kScissor2) >> 10u) & 0x3FFu;
    Target &rt = target_for(fb, stride == 0 ? 512u : stride, format, sy2 + 1u);
    current_ = &rt;
    if (rt.last_draw != frame_) drop_glow(rt); // another picture
    rt.last_draw = frame_;
    through_ = (R(kVertexType) & (1u << 23u)) != 0;
    s.target = &rt;
    s.through = through_;

    const bool clear = (R(kClearMode) & 1u) != 0;
    const bool textured = !clear && (R(kTextureMapEnable) & 1u) != 0;
    // Projected shadows, as the OpenGL renderer runs them: the opaque 3D drawn into a screen-sized target is the scene; when
    // 2D drawing starts over it (the HUD), the shadows are worked out and multiplied into what was drawn so far. Once per
    // picture, before SMAA.
    if (live_->shadow.load(std::memory_order_relaxed) && !clear && screen_sized(rt)) {
        if (!through_) {
            shadow_->note_scene(ge, rt.address, frame_);
        } else if (shadow_->due(rt.address, frame_)) {
            run_shadow(rt);
        }
    }
    // The game's fires drawn anew go over the 3D and its shadows, before SMAA and the 2D.
    if (!flames_.empty() && through_ && !clear && screen_sized(rt)) draw_flames(rt, fire_view_);
    // SMAA, as the OpenGL renderer runs it: once a flip, on the 3D drawn into a screen-sized target, where the 2D over it
    // (the HUD, text) begins. The batches before were drawn (prepare); a texture this draw takes of the target is copied
    // after it.
    if (!clear && screen_sized(rt)) {
        if (!through_) {
            smaa_scene_address_ = rt.address;
            smaa_scene_frame_ = frame_;
        } else if (live_->smaa.load(std::memory_order_relaxed) && smaa_scene_frame_ == frame_ && smaa_done_frame_ != frame_ &&
                   smaa_scene_address_ == rt.address) {
            smaa_done_frame_ = frame_;
            apply_smaa(rt);
        }
    }
    tex_width_ = tex_height_ = 1.0f;
    DrawConstants &k = s.constants;
    k.uv_xform[0] = k.uv_xform[1] = 1.0f;
    s.target_address = rt.address;
    s.key = state_key_;
    if (textured) {
        texture_self_sampled_ = false;
        texture_target_ = 0;
        s.texture = texture_for(ge, k.uv_xform);
        s.self_sampled = texture_self_sampled_;
        s.sampled_target = texture_target_;
        s.game_linear = (R(kTexFilter) & 0x100u) != 0;
        s.tex_width = tex_width_;
        s.tex_height = tex_height_;
        s.mips = tex_mips_;
        s.backdrop = tex_backdrop_;
        s.hd_text = tex_hd_text_;
        s.pack_filter = tex_filter_;
        const TextureSampling sampling = resolve_texture_sampling({
            live_->texture_filter.load(std::memory_order_relaxed),
            (R(kTexFilter) & 0x100u) != 0,
            through_,
            false,
            tex_hd_text_,
            tex_mips_,
            tex_filter_,
        });
        s.sampler = sampler_bits(sampling, (R(kTexWrap) & 1u) != 0, (R(kTexWrap) & 0x100u) != 0, tex_mips_);
    } else {
        s.texture = fallback_texture_.view;
        seen_v_ = nullptr; // untextured draws say nothing of the last texture's rows
        tex_holes_ = -1.0f;
        tex_hash_ = 0;
        tex_zone_ = -1;
    }
    if (!textured) tex_fire_ = fire::Kind::None;
    s.textured = textured;
    shadow_texture_holes_ = tex_holes_;
    shadow_texture_hash_ = tex_hash_;
    shadow_texture_zone_ = tex_zone_;
    shadow_->tags(tex_hash_, textured, s.haze, s.listed);
    s.tex_hash = textured ? tex_hash_ : 0;

    // Scissor, in the target's pixels at the internal resolution.
    const std::uint32_t sc = static_cast<std::uint32_t>(scale_);
    const std::uint32_t x2 = std::min(sx2, rt.width - 1u), y2 = std::min(sy2, rt.height - 1u);
    s.scissor_box[0] = sx1;
    s.scissor_box[1] = sy1;
    s.scissor_box[2] = x2;
    s.scissor_box[3] = y2;
    s.clear = clear;
    s.see_through = textured && (R(kAlphaBlendEnable) & 1u) != 0;
    s.overlay = s.see_through && (R(kZWriteDisable) & 1u) != 0;
    s.skinned = ((R(kVertexType) >> 9u) & 3u) != 0;
    if (sx1 > x2 || sy1 > y2) {
        s.scissor = {{0, 0}, {0, 0}};
    } else {
        s.scissor = {{static_cast<std::int32_t>(sx1 * sc), static_cast<std::int32_t>(sy1 * sc)},
                     {(x2 - sx1 + 1u) * sc, (y2 - sy1 + 1u) * sc}};
    }
    k.target[0] = static_cast<float>(rt.width);
    k.target[1] = static_cast<float>(rt.height);
    k.misc[0] = clear ? 1 : 0;
    k.tex[0] = textured ? 1 : 0;

    PipelineKey &p = s.pipeline;
    if (clear) {
        const std::uint32_t cm = R(kClearMode);
        const bool rgb = (cm & 0x100u) != 0, alpha = (cm & 0x200u) != 0, depth = (cm & 0x400u) != 0;
        p.blend = 0;
        p.write_mask = static_cast<std::uint8_t>((rgb ? 7u : 0u) | (alpha ? 8u : 0u));
        p.depth_test = 1;
        p.depth_compare = 1; // always
        p.depth_write = depth ? 1 : 0;
        k.misc[3] = 1;
        setup_ = s;
        return;
    }
    const std::uint32_t func = R(kTexFunc);
    k.tex[1] = static_cast<std::int32_t>(func & 7u);
    k.tex[2] = (func & 0x100u) != 0 ? 1 : 0;
    k.tex[3] = (func & 0x10000u) != 0 ? 1 : 0;
    unpack_rgb(R(kTexEnvColor), k.env);
    k.misc[1] = !through_ && (R(kFogEnable) & 1u) != 0 ? 1 : 0;
    unpack_rgb(R(kFogColor), k.fog_color);
    if ((R(kAlphaTestEnable) & 1u) != 0) {
        const std::uint32_t at = R(kAlphaTest);
        k.misc[3] = static_cast<std::int32_t>(at & 7u);
        k.alpha[0] = static_cast<std::int32_t>((at >> 8u) & 0xFFu);
        k.alpha[1] = static_cast<std::int32_t>((at >> 16u) & 0xFFu);
    } else {
        k.misc[3] = 1;
    }
    const std::uint32_t minz = R(kMinZ) & 0xFFFFu, maxz = R(kMaxZ) & 0xFFFFu;
    k.misc[2] = !through_ && maxz != 0 && (minz != 0 || maxz != 0xFFFFu) ? 1 : 0;
    k.zrange[0] = static_cast<float>(minz);
    k.zrange[1] = static_cast<float>(maxz);

    if ((R(kZTestEnable) & 1u) != 0) {
        p.depth_test = 1;
        p.depth_compare = static_cast<std::uint8_t>(R(kZTest) & 7u);
        p.depth_write = (R(kZWriteDisable) & 1u) == 0 ? 1 : 0;
    }
    if ((R(kAlphaBlendEnable) & 1u) != 0) {
        const std::uint32_t mode = R(kBlendMode);
        bool constant_a = false, constant_b = false;
        const std::uint32_t fix_a = R(kBlendFixedA), fix_b = R(kBlendFixedB);
        const VkBlendFactor src = blend_factor(mode & 0xFu, true, fix_a, constant_a);
        VkBlendFactor dst = blend_factor((mode >> 4u) & 0xFu, false, fix_b, constant_b);
        std::uint32_t constant = constant_a ? fix_a : fix_b;
        if (constant_a && constant_b && (fix_a & 0xFFFFFFu) != (fix_b & 0xFFFFFFu)) {
            // One constant color only: B = 1 - A is the usual case.
            dst = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
            constant = fix_a;
        }
        unpack_rgb(constant, s.blend_constant);
        p.blend = 1;
        p.src = static_cast<std::uint8_t>(src);
        p.dst = static_cast<std::uint8_t>(dst);
        p.op = static_cast<std::uint8_t>(std::min<std::uint32_t>((mode >> 8u) & 0xFu, 5u));
    }
    // Write masks (a channel is written unless every bit of it is masked).
    const std::uint32_t mask = R(kMaskRgb);
    const bool keep_alpha = (R(kStencilTestEnable) & 1u) != 0 || (R(kMaskAlpha) & 0xFFu) == 0xFFu;
    p.write_mask = static_cast<std::uint8_t>(((mask & 0xFFu) != 0xFFu ? 1u : 0u) | (((mask >> 8u) & 0xFFu) != 0xFFu ? 2u : 0u) |
                                             (((mask >> 16u) & 0xFFu) != 0xFFu ? 4u : 0u) | (!keep_alpha ? 8u : 0u));
    setup_ = s;
}

void VulkanBackend::push(const gpu::Vertex &v, const gpu::Vertex *color_from) {
    const gpu::Vertex &c = color_from != nullptr ? *color_from : v;
    GpuVertex g{};
    g.x = v.x;
    g.y = v.y;
    g.z = v.z;
    g.inv_w = through_ ? 1.0f : (v.w > 0.0f ? v.w : 1.0f);
    g.u = through_ ? v.u / tex_width_ : v.u;
    g.v = through_ ? v.v / tex_height_ : v.v;
    // Texture packs hash 512-tall textures drawn in through mode only down to the lowest row drawn.
    if (seen_v_ != nullptr && through_ && v.v > static_cast<float>(*seen_v_)) *seen_v_ = static_cast<std::uint16_t>(std::min(512.0f, std::ceil(v.v)));
    g.color[0] = to_byte(c.r); g.color[1] = to_byte(c.g); g.color[2] = to_byte(c.b); g.color[3] = to_byte(c.a);
    g.spec[0] = to_byte(c.sr); g.spec[1] = to_byte(c.sg); g.spec[2] = to_byte(c.sb); g.spec[3] = 0;
    g.fog = v.fog;
    if (batch_.empty()) batch_layer_ = draw_layer_, batch_depth_ = draw_depth_;
    batch_.push_back(g);
}

// What the next flip draws of its fires: all there is with the setting on. MHF_FIRE=original, light, flames or full chooses, and
// MHF_FIRE_TURNS=<seconds> shows those one after the other, for comparing pictures and the GPU's time in one run ("[lab] variant 0" to "3"; under 4
// seconds, as the steps are told every 4 anyway). The shadows' own turns (MHF_SHADOW_FIGURES=ab) wait meanwhile: one thing at a time.
void VulkanBackend::choose_fire() {
    static constexpr const char *kNames[] = {"original", "light", "flames", "full"};
    static const int asked = [] {
        const char *v = std::getenv("MHF_FIRE");
        for (int i = 0; v != nullptr && i < 4; ++i) {
            if (std::strcmp(v, kNames[i]) == 0) return i;
        }
        return -1;
    }();
    static const double turns = std::getenv("MHF_FIRE_TURNS") != nullptr ? std::atof(std::getenv("MHF_FIRE_TURNS")) : 0.0;
    int level = asked >= 0 ? asked : live_->fire.load(std::memory_order_relaxed) ? kMostFire : fire::kOriginal;
    if (turns > 0.0) {
        level = static_cast<int>(std::chrono::duration<double>(Clock::now().time_since_epoch()).count() / turns) % (kMostFire + 1);
        if (level != fire_level_) std::fprintf(stderr, "[fire] %s\n", kNames[level]);
    }
    const int before = fire_level_;
    // From three players on one screen on, the light on the surroundings goes: the GPU draws each player's picture.
    if (live_->views.load(std::memory_order_relaxed) >= 3) level = std::min<int>(level, fire::kFlames);
    if (turns > 0.0 && level != before && gpu_steps_.on) gpu_steps_.report(before);
    fire_level_ = level;
}

// The pass that draws into a target's colour alone (color_framebuffer), so that its depth can be read: the shadows' and the fires'.
bool VulkanBackend::make_color_pass() {
    if (shadow_color_pass_ != VK_NULL_HANDLE) return true;
    VkAttachmentDescription attachment{};
    attachment.format = kColorFormat;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_GENERAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    auto pass = vk::make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
    pass.attachmentCount = 1;
    pass.pAttachments = &attachment;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    return vk::check(api_.vkCreateRenderPass(dev_, &pass, nullptr, &shadow_color_pass_), "vkCreateRenderPass (colour)");
}

// What the flames are drawn with, made with the renderer where they are on (init), else when the first one shows. False (told
// once): the game's own are drawn.
bool VulkanBackend::fire_setup() {
    if (fire_tried_) return fire_ready_;
    fire_tried_ = true;
    if (!depth_sampled_ || !make_color_pass()) return false;
    const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(FireConstants)};
    auto layout = vk::make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &set_layout_;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!vk::check(api_.vkCreatePipelineLayout(dev_, &layout, nullptr, &fire_layout_), "vkCreatePipelineLayout (fire)")) return false;
    const VkShaderModule vs = shader_module(vk::kFireVertSpirv, sizeof vk::kFireVertSpirv);
    const auto made = [&](VkShaderModule fs, VkBlendFactor src, VkBlendFactor dst, bool glow = false) {
        if (vs == VK_NULL_HANDLE || fs == VK_NULL_HANDLE) return VkPipeline{};
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
        const VkVertexInputBindingDescription binding{0, sizeof(FireVertex), VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription attributes[4] = {
            {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(FireVertex, pos)},
            {1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(FireVertex, at)},
            {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(FireVertex, fire)},
            {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(FireVertex, centre)},
        };
        auto input = vk::make<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
        input.vertexBindingDescriptionCount = 1;
        input.pVertexBindingDescriptions = &binding;
        input.vertexAttributeDescriptionCount = 4;
        input.pVertexAttributeDescriptions = attributes;
        auto assembly = vk::make<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        auto viewport = vk::make<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
        viewport.viewportCount = viewport.scissorCount = 1;
        auto raster = vk::make<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
        raster.depthClampEnable = c_->features.depthClamp ? VK_TRUE : VK_FALSE;
        raster.lineWidth = 1.0f;
        auto multisample = vk::make<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = src;
        blend.dstColorBlendFactor = dst;
        if (glow) blend.colorBlendOp = VK_BLEND_OP_MAX;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
        auto blending = vk::make<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
        blending.attachmentCount = 1;
        blending.pAttachments = &blend;
        const VkDynamicState states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        auto dynamic = vk::make<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = states;
        auto info = vk::make<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
        info.stageCount = 2;
        info.pStages = stages;
        info.pVertexInputState = &input;
        info.pInputAssemblyState = &assembly;
        info.pViewportState = &viewport;
        info.pRasterizationState = &raster;
        info.pMultisampleState = &multisample;
        info.pColorBlendState = &blending;
        info.pDynamicState = &dynamic;
        info.layout = fire_layout_;
        info.renderPass = glow ? glow_pass_ : shadow_color_pass_;
        VkPipeline p{};
        if (!vk::check(api_.vkCreateGraphicsPipelines(dev_, c_->pipeline_cache, 1, &info, nullptr, &p), "vkCreateGraphicsPipelines (fire)")) return VkPipeline{};
        c_->pipeline_cache_changed();
        return p;
    };
    fire_flame_pipeline_ = made(shader_module(vk::kFireFlameFragSpirv, sizeof vk::kFireFlameFragSpirv), VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    fire_light_pipeline_ = made(shader_module(vk::kFireLightFragSpirv, sizeof vk::kFireLightFragSpirv), VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE); // added as a share of what is there
    fire_ready_ = fire_flame_pipeline_ != VK_NULL_HANDLE && fire_light_pipeline_ != VK_NULL_HANDLE;
    if (fire_ready_ && c_->hdr && glow_setup()) {
        fire_glow_pipeline_ = made(shader_module(vk::kFireGlowFragSpirv, sizeof vk::kFireGlowFragSpirv), VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ONE, true);
    }
    std::fprintf(stderr, "[vulkan] fires: %s\n", fire_ready_ ? "flames and their light drawn anew" : "no pipelines, the game's own flames");
    return fire_ready_;
}

// A batch that is a flame's picture, as it is placed at the moment `t`: kept for draw_flames, which draws a finer one in its
// place. False: draw it as it is.
bool VulkanBackend::gather_flame(const Setup &setup, float t, std::span<const GpuVertex> vertices) {
    const fire::Shown &shown = setup.fire;
    if (shown.kind != fire::Kind::Flames || shown.level < fire::kFlames || !fire_ready_) return false;
    const auto corner = [&](const GpuVertex &v) {
        return fire::Corner{v.x, v.y, v.z, v.inv_w, (v.u - shown.cell[0]) * 4.0f, 1.0f - (v.v - shown.cell[1]) * 4.0f};
    };
    Flame f;
    bool flat = false;
    for (std::size_t i = 0; i + 3 <= vertices.size() && !flat; i += 3) {
        flat = fire::Sheet::through(corner(vertices[i]), corner(vertices[i + 1]), corner(vertices[i + 2]), f.sheet);
    }
    if (!flat) return true; // out of the picture, or seen from its edge
    const fire::View &view = showing_between_ ? flip_.fire_view : fire_view_;
    f.leans = view.lean(f.sheet);
    fire::Corner foot, top, middle;
    if (!f.sheet.at(0.5f, 0.0f, foot) || !f.sheet.at(0.5f, 1.0f, top) || !f.sheet.at(0.5f, 0.36f, middle)) return true;
    const auto a = view.eye(foot), b = view.eye(top);
    f.middle = view.eye(middle);
    f.height = std::hypot(b[0] - a[0], b[1] - a[1], b[2] - a[2]);
    const double seconds = shown.seconds(t);
    f.power = 1.0f + 0.6f * (fire::brightness(shown.seed, seconds) - 1.0f);
    f.seconds = static_cast<float>(std::fmod(seconds + 1024.0 * static_cast<double>(fire::own(shown.seed, 20)), 1024.0));
    f.noise = 64.0f * fire::own(shown.seed, 21);
    f.glows = shown.level >= fire::kGlow;
    flames_.push_back(f);
    return true;
}

// The two pictures of the candles, one fading into the other.
void VulkanBackend::draw_candles(const Setup &setup, Target &rt, float t, std::span<const GpuVertex> vertices) {
    const fire::Shown &shown = setup.fire;
    const float first = fire::first_candle(shown.seed, shown.seconds(t));
    const bool shows_first = shown.cell[1] < 0.25f || shown.cell[1] > 0.75f;
    for (const bool other : {false, true}) {
        const float share = shows_first != other ? first : fire::kBothCandles - first;
        const Slice slice = allocate(vertices.size_bytes(), sizeof(GpuVertex));
        if (slice.data == nullptr || vertices.empty()) return;
        auto *out = reinterpret_cast<GpuVertex *>(slice.data);
        for (std::size_t i = 0; i < vertices.size(); ++i) {
            GpuVertex v = vertices[i];
            v.color[3] = static_cast<std::uint8_t>(std::min(static_cast<float>(v.color[3]) * share + 0.5f, 255.0f));
            if (other) v.v += shown.cell[1] >= 0.5f ? -0.5f : 0.5f;
            out[i] = v;
        }
        draw_vertices(setup, rt, slice, static_cast<std::uint32_t>(vertices.size()));
    }
}

// The flames gathered, over the 3D drawn into `rt` so far: first their light on what is around them, then themselves.
void VulkanBackend::draw_flames(Target &rt, const fire::View &view) {
    std::vector<Flame> flames;
    flames.swap(flames_); // nothing drawn here gathers again
    if (failed_ || !fire_ready_ || rt.framebuffer == VK_NULL_HANDLE) return;
    end_pass();
    gpu_step(kGpuDrawing);
    const VkFramebuffer target = color_framebuffer(rt);
    if (target == VK_NULL_HANDLE) return;
    const float width = static_cast<float>(rt.width), height = static_cast<float>(rt.height);
    fire_vertices_.clear();
    const auto add = [&](const Flame &f, const std::array<fire::Corner, 4> &corners, float glow, const std::array<float, 3> &centre, float reach) {
        for (const std::size_t i : {0u, 1u, 2u, 1u, 3u, 2u}) {
            const fire::Corner &c = corners[i];
            fire_vertices_.push_back({{c.x, c.y, c.z, c.inv_w}, {c.across, c.up}, {f.noise, f.seconds, f.power, glow}, {centre[0], centre[1], centre[2], reach}});
        }
    };
    // How much of a flame's light is left as it goes out of the picture: the game stops drawing it somewhere past the edge.
    const auto seen = [&](const Flame &f) {
        fire::Corner c;
        if (!f.sheet.at(0.5f, 0.36f, c)) return 0.0f;
        const float past = std::max({-c.x, c.x - std::min(width, 480.0f), -c.y, c.y - std::min(height, 272.0f), 0.0f});
        return std::clamp(1.0f - past / 60.0f, 0.0f, 1.0f);
    };
    for (const Flame &f : flames) {
        const float glow = f.glows ? seen(f) : 0.0f, reach = f.height * kFireReach;
        if (glow <= 0.0f) continue;
        // The rectangle around all it reaches; the whole picture from within.
        const float w = view.proj[3] * f.middle[2] + view.proj[5], front = w - reach;
        float box[4] = {0.0f, 0.0f, width, height};
        if (front > 1.0f) {
            const float cx = f.middle[0] * view.proj[0] * view.scale[0], cy = f.middle[1] * view.proj[1] * view.scale[1];
            const float rx = std::fabs(reach * view.proj[0] * view.scale[0]), ry = std::fabs(reach * view.proj[1] * view.scale[1]);
            box[0] = std::max(0.0f, std::min((cx - rx) / front, (cx - rx) / (w + reach)) + view.centre[0]);
            box[1] = std::max(0.0f, std::min((cy - ry) / front, (cy - ry) / (w + reach)) + view.centre[1]);
            box[2] = std::min(width, std::max((cx + rx) / front, (cx + rx) / (w + reach)) + view.centre[0]);
            box[3] = std::min(height, std::max((cy + ry) / front, (cy + ry) / (w + reach)) + view.centre[1]);
        }
        if (box[0] >= box[2] || box[1] >= box[3]) continue;
        add(f, {fire::Corner{box[0], box[1]}, {box[2], box[1]}, {box[0], box[3]}, {box[2], box[3]}}, glow, f.middle, reach);
    }
    const auto lights = static_cast<std::uint32_t>(fire_vertices_.size());
    for (const Flame &f : flames) {
        const float glow = f.glows ? seen(f) : 0.0f;
        std::array<fire::Corner, 4> corners;
        const auto sheet = [&](float side, float below, float above) {
            return f.sheet.at(-side, above, corners[0]) && f.sheet.at(1.0f + side, above, corners[1]) && f.sheet.at(-side, -below, corners[2]) &&
                   f.sheet.at(1.0f + side, -below, corners[3]);
        };
        if (!(glow > 0.0f && sheet(0.75f, 1.1f, 1.82f)) && !sheet(0.16f, 0.16f, 1.02f)) continue;
        add(f, corners, glow, {f.leans}, f.height * 4.0f);
    }
    if (fire_vertices_.empty()) return;
    const VkDeviceSize bytes = fire_vertices_.size() * sizeof(FireVertex);
    const Slice slice = allocate(bytes, 16);
    const VkDescriptorSet depth = descriptor_for(rt.depth.view, samplers_[2 | 4]);
    if (slice.data == nullptr || depth == VK_NULL_HANDLE) return;
    std::memcpy(slice.data, fire_vertices_.data(), bytes);
    FireConstants k{};
    k.target[0] = width, k.target[1] = height;
    k.depth[0] = view.scale[2], k.depth[1] = view.centre[2];
    k.proj[0] = view.proj[2], k.proj[1] = view.proj[3], k.proj[2] = view.proj[4], k.proj[3] = view.proj[5];
    k.vp[0] = view.scale[0] * view.proj[0], k.vp[1] = view.scale[1] * view.proj[1], k.vp[2] = view.centre[0], k.vp[3] = view.centre[1];
    k.pixels[0] = width / static_cast<float>(rt.color.width), k.pixels[1] = height / static_cast<float>(rt.color.height);
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    auto info = vk::make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    info.renderPass = shadow_color_pass_;
    info.framebuffer = target;
    info.renderArea = {{0, 0}, {rt.color.width, rt.color.height}};
    api_.vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(rt.color.width), static_cast<float>(rt.color.height), 0.0f, 1.0f};
    api_.vkCmdSetViewport(cmd, 0, 1, &viewport);
    const VkRect2D shown{{0, 0}, {std::min(rt.width, 480u) * static_cast<std::uint32_t>(scale_), std::min(rt.height, 272u) * static_cast<std::uint32_t>(scale_)}};
    api_.vkCmdSetScissor(cmd, 0, 1, &shown);
    api_.vkCmdPushConstants(cmd, fire_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof k, &k);
    api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fire_layout_, 0, 1, &depth, 0, nullptr);
    api_.vkCmdBindVertexBuffers(cmd, 0, 1, &slice.buffer, &slice.offset);
    const auto all = static_cast<std::uint32_t>(fire_vertices_.size());
    bool flames_drawn = false;
    if (lights != 0) {
        api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fire_light_pipeline_);
        api_.vkCmdDraw(cmd, lights, 1, 0, 0);
    }
    if (all != lights) {
        api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fire_flame_pipeline_);
        api_.vkCmdDraw(cmd, all - lights, 1, lights, 0);
        flames_drawn = true;
    }
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
    gpu_step(kGpuFire);
    if (!flames_drawn || fire_glow_pipeline_ == VK_NULL_HANDLE) return;
    cover_glow(); // what was drawn over the flames before these
    if (!glow_target(rt)) return;
    begin_glow(rt, rt.glowing == 0);
    rt.glowing = ++glows_;
    api_.vkCmdSetScissor(cmd, 0, 1, &shown);
    api_.vkCmdPushConstants(cmd, fire_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof k, &k);
    api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fire_layout_, 0, 1, &depth, 0, nullptr);
    api_.vkCmdBindVertexBuffers(cmd, 0, 1, &slice.buffer, &slice.offset);
    api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fire_glow_pipeline_);
    api_.vkCmdDraw(cmd, all - lights, 1, lights, 0);
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
}

// ---------------------------------------------------------------- what glows on an HDR display

bool VulkanBackend::glow_setup() {
    if (glow_tried_) return glow_ready_;
    glow_tried_ = true;
    if (!depth_sampled_) return false;
    for (const bool first : {false, true}) {
        VkAttachmentDescription attachment{};
        attachment.format = VK_FORMAT_R8_UNORM;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = first ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_GENERAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color;
        auto pass = vk::make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        pass.attachmentCount = 1;
        pass.pAttachments = &attachment;
        pass.subpassCount = 1;
        pass.pSubpasses = &subpass;
        if (!vk::check(api_.vkCreateRenderPass(dev_, &pass, nullptr, first ? &glow_first_ : &glow_pass_), "vkCreateRenderPass (glow)")) return false;
    }
    cover_fs_ = shader_module(vk::kDrawCoverFragSpirv, sizeof vk::kDrawCoverFragSpirv);
    if (cover_fs_ == VK_NULL_HANDLE) return false;
    cover_pipeline_ = make_pipeline(PipelineKey{}, 3);
    light_pipeline_ = make_pipeline(PipelineKey{}, 4);
    glow_ready_ = cover_pipeline_ != VK_NULL_HANDLE;
    if (glow_ready_ && light_pipeline_ != VK_NULL_HANDLE) effects_share_ = hdr::effects_share(hdr::levels_now());
    return glow_ready_;
}

bool VulkanBackend::glow_target(Target &rt) {
    if (rt.glow_fb != VK_NULL_HANDLE) return true;
    if (rt.glow.image == VK_NULL_HANDLE) {
        if (!create_image(rt.color.width, rt.color.height, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, rt.glow)) {
            memory_short_ = true;
            return false;
        }
        VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
        initialize_layout(cmd, rt.glow.image, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    auto fb = vk::make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
    fb.renderPass = glow_pass_;
    fb.attachmentCount = 1;
    fb.pAttachments = &rt.glow.view;
    fb.width = rt.glow.width;
    fb.height = rt.glow.height;
    fb.layers = 1;
    if (!vk::check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &rt.glow_fb), "vkCreateFramebuffer (glow)")) rt.glow_fb = VK_NULL_HANDLE;
    return rt.glow_fb != VK_NULL_HANDLE;
}

// `first`: nothing in it glows yet.
void VulkanBackend::begin_glow(Target &rt, bool first) {
    end_pass();
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    if (first) barrier(cmd); // the last picture shown with it is done
    const VkClearValue nothing{};
    auto info = vk::make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    info.renderPass = first ? glow_first_ : glow_pass_;
    info.framebuffer = rt.glow_fb;
    info.renderArea = {{0, 0}, {rt.glow.width, rt.glow.height}};
    info.clearValueCount = first ? 1u : 0u;
    info.pClearValues = &nothing;
    api_.vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(rt.glow.width), static_cast<float>(rt.glow.height), 0.0f, 1.0f};
    api_.vkCmdSetViewport(cmd, 0, 1, &viewport);
}

// What was just drawn into `rt` hides what glows behind it: the display and text over a flame are not shown brighter with it.
void VulkanBackend::cover_later(const Setup &setup, Target &rt, const Slice &vertices, std::uint32_t count, VkDescriptorSet texture) {
    const PipelineKey &key = setup.pipeline;
    if ((key.write_mask & 7u) == 0) return;
    Cover c;
    c.target = &rt;
    c.constants = setup.constants;
    c.constants.alpha[2] = 1; // by its alpha
    if (key.blend == 0) {
        c.constants.alpha[2] = 3; // all of it
    } else if (key.dst == VK_BLEND_FACTOR_ONE) {
        c.constants.alpha[2] = 2; // by the light it adds
    } else if (key.dst == VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR) {
        c.constants.alpha[2] = 4; // by the game's fixed share
        c.constants.alpha[3] = std::bit_cast<std::int32_t>(std::max({setup.blend_constant[0], setup.blend_constant[1], setup.blend_constant[2]}));
    }
    c.scissor = setup.scissor;
    c.texture = texture;
    c.vertices = vertices;
    c.count = count;
    std::int32_t &does = c.constants.alpha[2];
    if (setup.glows && setup.widen == 1.0f) {
        c.light = true;
        does = 5 | static_cast<std::int32_t>(std::lround(effects_share_ * 255.0f)) << 17;
    }
    const float strength = key.src == VK_BLEND_FACTOR_CONSTANT_COLOR ? std::max({setup.blend_constant[0], setup.blend_constant[1], setup.blend_constant[2]}) : 1.0f;
    const bool by_alpha = !c.light || (key.src != VK_BLEND_FACTOR_ONE && key.src != VK_BLEND_FACTOR_CONSTANT_COLOR);
    does |= by_alpha ? 1 << 16 : static_cast<std::int32_t>(std::lround(strength * 255.0f)) << 8;
    const bool tested = !setup.clear && key.depth_test != 0;
    does |= static_cast<std::int32_t>(tested ? key.depth_compare & 7u : 1u) << 4 | (setup.soft ? 128 : 0);
    if (tested || setup.soft) covers_read_depth_ = true;
    if (c.light) {
        ++lights_told_;
    } else {
        ++covers_told_;
    }
    covers_.push_back(c);
}

// How many draws glow, now and then where any did.
void VulkanBackend::tell_glow() {
    if (++glow_pictures_ < 1200u) return;
    if (lights_told_ != 0) {
        std::fprintf(stderr, "[vulkan] HDR effects: %.2f draws per picture glow, %.2f drawn over them\n", lights_told_ / static_cast<double>(glow_pictures_),
                     covers_told_ / static_cast<double>(glow_pictures_));
    }
    lights_told_ = covers_told_ = glow_pictures_ = 0;
}

void VulkanBackend::cover_glow() {
    if (covers_.empty()) return;
    std::vector<Cover> covers;
    covers.swap(covers_);
    covers_read_depth_ = false;
    if (failed_) return;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    end_pass();
    gpu_step(kGpuDrawing);
    Target *open = nullptr;
    VkPipeline bound{};
    for (const Cover &c : covers) {
        if (c.target != open) {
            if (open != nullptr) {
                api_.vkCmdEndRenderPass(cmd);
                barrier(cmd);
            }
            open = c.target;
            const VkDescriptorSet depth = descriptor_for(open->depth.view, samplers_[2 | 4]);
            begin_glow(*open, std::exchange(open->glow_unmade, false));
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_soft_layout_, 1, 1, &depth, 0, nullptr);
            bound = {};
        }
        if (const VkPipeline pipeline = c.light ? light_pipeline_ : cover_pipeline_; pipeline != bound) {
            api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound = pipeline;
        }
        VkRect2D scissor = c.scissor;
        scissor.extent.width = std::min(scissor.extent.width, open->glow.width - std::min(open->glow.width, static_cast<std::uint32_t>(scissor.offset.x)));
        scissor.extent.height = std::min(scissor.extent.height, open->glow.height - std::min(open->glow.height, static_cast<std::uint32_t>(scissor.offset.y)));
        api_.vkCmdSetScissor(cmd, 0, 1, &scissor);
        api_.vkCmdPushConstants(cmd, draw_soft_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(DrawConstants), &c.constants);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_soft_layout_, 0, 1, &c.texture, 0, nullptr);
        const VkDeviceSize remainder = c.vertices.offset % sizeof(GpuVertex);
        api_.vkCmdBindVertexBuffers(cmd, 0, 1, &c.vertices.buffer, &remainder);
        api_.vkCmdDraw(cmd, c.count, 1, static_cast<std::uint32_t>(c.vertices.offset / sizeof(GpuVertex)), 0);
    }
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
    gpu_step(kGpuGlow);
}

void VulkanBackend::drop_glow(Target &rt) {
    if (rt.glowing == 0) return;
    rt.glowing = 0;
    rt.glow_unmade = false;
    std::erase_if(covers_, [&](const Cover &c) { return c.target == &rt; });
}

// A fire's light at the moment `t` between two flips (1: at the flip), in the vertices about to be drawn: led softly, where the
// game rolled a strength for the flip.
void VulkanBackend::lead_fire(const fire::Shown &shown, float t, GpuVertex *vertices, std::size_t count) {
    if (shown.kind != fire::Kind::Light || shown.level < fire::kSoftLight) return;
    const std::uint8_t strength = fire::strength(shown.seed, shown.seconds(t));
    for (std::size_t i = 0; i < count; ++i) vertices[i].color[3] = strength;
}

void VulkanBackend::draw_batch() {
    if (batch_.empty() && raw_batch_.empty()) return;
    if (!shows_display(hud_.display()) && !setup_.through && setup_.tex_hash != 0 &&
        std::ranges::find(live_->display_signs, setup_.tex_hash) != live_->display_signs.end()) {
        batch_.clear(); // a sign of the display the player left out: neither drawn nor kept for the in-between pictures
        batch_origins_.clear();
        raw_batch_.clear();
        raw_complete_ = true;
        return;
    }
    setup_.layer = batch_layer_;
    setup_.depth_line = batch_depth_;
    setup_.moving = shadow_->moving(batch_layer_, setup_.tex_hash, setup_.through, frame_);
    setup_.glows = false;
    if (effects_share_ > 0.0f) {
        const PipelineKey &key = setup_.pipeline;
        const bool adds = key.blend != 0 && key.op == 0 && key.dst == VK_BLEND_FACTOR_ONE &&
                          (key.src == VK_BLEND_FACTOR_SRC_ALPHA || key.src == VK_BLEND_FACTOR_ONE || key.src == VK_BLEND_FACTOR_CONSTANT_COLOR);
        setup_.glows = effects_.glows({setup_.through, setup_.clear, setup_.skinned, setup_.textured, adds, setup_.haze || setup_.listed,
                                       setup_.moving, setup_.tex_hash, setup_.layer}, frame_);
    }
    const Setup *setup = &setup_; // the batch's state: setup_, or placed_ when it was placed
    // The sharpness gauge's blade: where the game put it, before it is placed.
    std::optional<HudLayout::Box> blade;
    if (!sharpness_pass_ && setup_.through && setup_.textured && batch_.size() == 6 && live_->sharpness_left.load(std::memory_order_relaxed) >= 0.0f) {
        const HudLayout::Box box = HudLayout::box_of(std::span<const GpuVertex>(batch_));
        // (Portable 3rd draws it before the clock, in the layer known from the last flip.)
        if (is_sharpness_blade(box) || is_third_sharpness_blade(box)) blade = box;
    }
    hidden_ = false;
    if (!batch_.empty() && setup_.target != nullptr && !sharpness_pass_) setup = &place_batch();
    if (hidden_) blade.reset(); // the display's setting leaves the gauge out
    if (blade && !(is_sharpness_blade(*blade) ? hud_.in_quest_hud(batch_layer_) : hud_.in_third_quest_hud(batch_layer_))) blade.reset();
    std::array<GpuVertex, 6> blade_sprite;
    Setup blade_setup;
    if (blade) {
        std::copy_n(batch_.begin(), 6, blade_sprite.begin());
        blade_setup = *setup;
    }
    const std::vector<GpuVertex> *drawn = &batch_; // the batch's vertices, wherever they are now
    if (interpolate_ && setup_.target != nullptr) {
        if (tape_.size() >= 20000) { // a game that never flips: do not keep everything
            spare_.give_back(tape_);
            touched_.insert(~0u);
        }
        // A batch culled whole in this flip is kept for its triangles before clipping: in between it may show.
        TapeEntry e = spare_.take();
        e.setup = *setup;
        // The batch's lists go to the tape as they are, and gathering goes on with the spare's memory (emptied below).
        e.vertices.swap(batch_);
        e.origins.swap(batch_origins_);
        e.raw.swap(raw_batch_);
        e.raw_complete = raw_complete_;
        e.mask = {};
        tape_.push_back(std::move(e));
        batch_.clear();
        drawn = &tape_.back().vertices;
    }
    const std::vector<GpuVertex> &vertices = *drawn;
    batch_origins_.clear();
    raw_batch_.clear();
    raw_complete_ = true;
    if (vertices.empty() || failed_ || setup_.target == nullptr || setup_.target != current_) {
        batch_.clear();
        return;
    }
    const GpuVertex *data = vertices.data();
    if (setup->widen != 1.0f) { // recorded as placed; widened only to be drawn
        widened_.assign(vertices.begin(), vertices.end());
        HudLayout::widen(std::span<GpuVertex>(widened_), setup->widen);
        data = widened_.data();
    }
    // Projected shadows: worked out before the first haze over the scene; effects are drawn without writing the depth, and
    // see-through ones go into the mask as well (as the OpenGL renderer does it, shadow::Planner). Nothing of it while off.
    const bool shadows = live_->shadow.load(std::memory_order_relaxed);
    const shadow::Batch shadow_batch = shadows ? this->shadow_batch(*setup) : shadow::Batch{};
    const std::span<const GpuVertex> shadow_vertices(vertices);
    const bool haze = shadows && shadow_->is_haze(shadow_batch, shadow_vertices);
    if (shadows && shadow_->run_before(shadow_batch, shadow_vertices, haze, frame_)) {
        Target &rt = *setup_.target;
        run_shadow(rt);
        if (current_ != &rt || failed_) {
            batch_.clear();
            return;
        }
    }
    const bool effect = shadows && shadow_->effect(shadow_batch, shadow_vertices);
    const Setup *drawn_with = setup;
    if (effect && setup->pipeline.depth_write != 0) {
        effect_setup_ = *setup;
        effect_setup_.pipeline.depth_write = 0;
        drawn_with = &effect_setup_;
    }
    soft_setup_ = *drawn_with;
    const Setup *shown_with = soften(soft_setup_, vertices) ? &soft_setup_ : drawn_with;
    const VkDeviceSize bytes = vertices.size() * sizeof(GpuVertex);
    const Slice slice = allocate(bytes, sizeof(GpuVertex));
    if (gather_flame(*setup, 1.0f, vertices)) {
        // drawn anew where the 2D begins
    } else if (setup->fire.kind == fire::Kind::Candles && setup->fire.level >= fire::kSoftLight) {
        draw_candles(*setup, *setup_.target, 1.0f, vertices);
    } else if (slice.data != nullptr) {
        std::memcpy(slice.data, data, bytes);
        if (const float over = lens_fade(*setup, vertices); over > 0.0f) fade_at_lens(vertices, reinterpret_cast<GpuVertex *>(slice.data), over);
        lead_fire(setup->fire, 1.0f, reinterpret_cast<GpuVertex *>(slice.data), vertices.size());
        draw_vertices(*shown_with, *setup_.target, slice, static_cast<std::uint32_t>(vertices.size()));
        if (const shadow::MaskUse use = shadows ? shadow_->after(shadow_batch, shadow_vertices, haze, effect, frame_) : shadow::MaskUse{};
            use.wanted) {
            if (drawn != &batch_) tape_.back().mask = use;
            shadow_mask_effect(*drawn_with, *setup_.target, slice, static_cast<std::uint32_t>(vertices.size()), use, *shown_with);
        }
    }
    batch_.clear();
    if (blade) sharpness_overlay(*blade, blade_setup, blade_sprite);
}

// The sharpness gauge (as GlBackend::sharpness_overlay): the blade's sprite was just drawn. Its texels are read once per
// texture to find the blade's columns; then the worn part, darkened, and a light edge where what is left ends are cut from
// the same sprite and drawn right over it, before its outline, through everything a batch goes through (in-between
// pictures included).
void VulkanBackend::sharpness_overlay(const HudLayout::Box &box, const Setup &placed, const std::array<GpuVertex, 6> &sprite) {
    float u_lo = 1e9f, u_hi = -1e9f, v_lo = 1e9f, v_hi = -1e9f;
    for (const GpuVertex &v : sprite) {
        u_lo = std::min(u_lo, v.u);
        u_hi = std::max(u_hi, v.u);
        v_lo = std::min(v_lo, v.v);
        v_hi = std::max(v_hi, v.v);
    }
    const float *const xform = placed.constants.uv_xform; // a pack's image covers the game's texture scaled
    if (!blade_texels_ || blade_texels_->view != placed.texture) {
        const Image *image = nullptr; // an HD text page or a copy of a target is not the blade
        for (const auto &[key, t] : textures_) {
            if (t.image.view == placed.texture) image = &t.image;
        }
        for (const auto &[name, p] : pack_images_) {
            if (p.image.view == placed.texture) image = &p.image;
        }
        BladeTexels measured{placed.texture, {}, std::nullopt};
        if (image != nullptr) {
            const int tw = static_cast<int>(image->width), th = static_cast<int>(image->height);
            const auto texel = [](float t, float scale, float offset, int n) {
                return std::clamp(static_cast<int>(std::lround((t * scale + offset) * static_cast<float>(n))), 0, n);
            };
            const int x0 = texel(u_lo, xform[0], xform[2], tw), x1 = texel(u_hi, xform[0], xform[2], tw);
            const int y0 = texel(v_lo, xform[1], xform[3], th), y1 = texel(v_hi, xform[1], xform[3], th);
            if (x1 > x0 && y1 > y0) {
                measured.rect = {x0, y0, x1 - x0, y1 - y0};
                const std::size_t bytes = static_cast<std::size_t>(x1 - x0) * static_cast<std::size_t>(y1 - y0) * 4u;
                end_pass();
                const Slice out = allocate(bytes, 16);
                if (out.data == nullptr) return;
                VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
                VkBufferImageCopy copy{};
                copy.bufferOffset = out.offset;
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageOffset = {x0, y0, 0};
                copy.imageExtent = {static_cast<std::uint32_t>(x1 - x0), static_cast<std::uint32_t>(y1 - y0), 1};
                api_.vkCmdCopyImageToBuffer(cmd, image->image, VK_IMAGE_LAYOUT_GENERAL, out.buffer, 1, &copy);
                barrier(cmd);
                if (!submit(true)) return; // waits for the GPU: once per texture
                if (const auto columns = blade_columns(std::span<const std::uint8_t>(out.data, bytes), x1 - x0, y1 - y0)) {
                    const auto to_u = [&](float c) {
                        return ((static_cast<float>(x0) + c * static_cast<float>(x1 - x0)) / static_cast<float>(tw) - xform[2]) / xform[0];
                    };
                    measured.columns = std::array<float, 2>{to_u((*columns)[0]), to_u((*columns)[1])};
                }
                std::fprintf(stderr, "[sharpness] blade in a %dx%d texture, texels %d,%d %dx%d: %s\n", tw, th, x0, y0, x1 - x0,
                             y1 - y0, measured.columns ? "found" : "not found");
            }
        }
        blade_texels_ = measured;
    }
    if (!blade_texels_->columns) return;
    // The hilt is on the side of the sprite's left edge (where the game puts the handle), the tip on the other.
    float u_at_left = sprite[0].u, x_left = sprite[0].x;
    for (const GpuVertex &v : sprite) {
        if (v.x < x_left) x_left = v.x, u_at_left = v.u;
    }
    auto ends = *blade_texels_->columns;
    if (std::fabs(ends[1] - u_at_left) < std::fabs(ends[0] - u_at_left)) std::swap(ends[0], ends[1]);
    if (is_third_sharpness_blade(box)) {
        const float *at = kThirdSharpnessBladeBox;
        ends = blade_past_handle(ends, u_at_left, u_at_left == u_lo ? u_hi : u_lo, (kThirdSharpnessBladeShown - at[0]) / (at[2] - at[0]));
    }
    // The light edge: 0.8 of the canvas's pixels wide, as the sprite measures them before sizing.
    const float edge = 0.8f * (u_hi - u_lo) / std::max(1.0f, box.x2 - box.x1);
    const BladeParts parts = blade_parts(ends, live_->sharpness_left.load(std::memory_order_relaxed), edge);
    const auto add = [&](const std::optional<std::array<float, 2>> &columns, std::uint8_t grey, std::uint8_t alpha) {
        if (!columns) return;
        std::array<GpuVertex, 6> piece = sprite;
        if (!cut_sprite_to_columns(std::span<GpuVertex>(piece), (*columns)[0], (*columns)[1])) return;
        for (GpuVertex &v : piece) {
            v.color[0] = v.color[1] = v.color[2] = grey;
            v.color[3] = static_cast<std::uint8_t>(alpha * v.color[3] / 255u);
        }
        batch_.insert(batch_.end(), piece.begin(), piece.end());
    };
    add(parts.worn, 0, 158);   // black at 62 %
    add(parts.edge, 255, 217); // white at 85 %
    if (batch_.empty()) return;
    // The texture modulated by the vertices' colour, blended over what is there. The game's state comes back after.
    const Setup kept = std::exchange(setup_, placed);
    setup_.constants.tex[1] = 0; // modulate, with the texture's alpha, not doubled
    setup_.constants.tex[2] = 1;
    setup_.constants.tex[3] = 0;
    setup_.pipeline.blend = 1;
    setup_.pipeline.src = static_cast<std::uint8_t>(VK_BLEND_FACTOR_SRC_ALPHA);
    setup_.pipeline.dst = static_cast<std::uint8_t>(VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    setup_.pipeline.op = 0;
    sharpness_pass_ = true;
    draw_batch();
    sharpness_pass_ = false;
    setup_ = kept;
}

// HUD size and widescreen for the batch about to be drawn (hud_layout.hpp): 2D on a shown screen is placed, its
// scissor following it and its texture filtered (and clamped, when it stays inside the texture); a 3D overlay is
// widened with a wider picture. Returns the batch's state: setup_ as it is, or placed_.
const VulkanBackend::Setup &VulkanBackend::place_batch() {
    if (setup_.through) {
        HudLayout::Batch2d batch;
        batch.layer = batch_layer_;
        batch.target = setup_.target_address;
        batch.clear = setup_.clear;
        batch.self_sampled = setup_.self_sampled;
        batch.textured = setup_.textured;
        batch.tex_width = setup_.tex_width;
        batch.tex_height = setup_.tex_height;
        batch.backdrop = setup_.backdrop;
        if (!batch_.empty()) std::memcpy(&batch.colour, batch_.front().color, 4);
        batch.clears_colour = setup_.clear && (key_reg(setup_.key, kClearMode) & 0x100u) != 0;
        batch.scissor1 = key_reg(setup_.key, kScissor1);
        batch.scissor2 = key_reg(setup_.key, kScissor2);
        batch.blend = key_reg(setup_.key, kAlphaBlendEnable);
        const HudLayout::Placement p =
            hud_.place_2d(std::span<GpuVertex>(batch_), batch, live_->hud_size.load(std::memory_order_relaxed));
        if (p.hidden) {
            hidden_ = true;
            return setup_;
        }
        if (!p.resized()) return setup_;
        placed_ = setup_;
        if (setup_.textured) {
            const TextureSampling sampling = resolve_texture_sampling({live_->texture_filter.load(std::memory_order_relaxed),
                                                                       setup_.game_linear, true, true, setup_.hd_text,
                                                                       setup_.mips, setup_.pack_filter});
            placed_.sampler = sampler_bits(sampling, p.clamp || (setup_.sampler & 2u) != 0, p.clamp || (setup_.sampler & 4u) != 0,
                                           setup_.mips);
        }
        const std::uint32_t *b = setup_.scissor_box;
        if (p.keep_scissor) {
            // names over hunters, or a HUD's text of both sides: each piece has its own place, the game's scissor stays
        } else if (b[0] > b[2] || b[1] > b[3]) {
            placed_.scissor = {{0, 0}, {0, 0}};
        } else {
            const auto px = [&](float v) { return static_cast<std::int32_t>(std::lround(v * static_cast<float>(scale_))); };
            const std::int32_t left = std::max(0, px(p.x(static_cast<float>(b[0])))), top = std::max(0, px(p.y(static_cast<float>(b[1]))));
            const std::int32_t right = px(p.x(static_cast<float>(b[2] + 1u))), bottom = px(p.y(static_cast<float>(b[3] + 1u)));
            placed_.scissor = {{left, top}, {static_cast<std::uint32_t>(std::max(0, right - left)), static_cast<std::uint32_t>(std::max(0, bottom - top))}};
        }
        return placed_;
    }
    if (!hud_.is_shown(setup_.target_address)) return setup_;
    const float widen = hud_.note_3d(std::span<const GpuVertex>(batch_), setup_.clear, setup_.overlay, setup_.skinned,
                                     setup_.see_through);
    if (widen == 1.0f) return setup_;
    placed_ = setup_;
    placed_.widen = widen;
    return placed_;
}

// Draws `count` vertices from `vertices` into `rt` with the state of `setup`. Only the state that differs from the last
// draw of the pass is recorded; the vertices are drawn from the start of their buffer (firstVertex), so that the draws
// of one arena chunk share a single vertex buffer binding.
void VulkanBackend::draw_vertices(const Setup &setup, Target &rt, const Slice &vertices, std::uint32_t count) {
    // The effects before this one are tested against the depth as it was when they were drawn.
    if (!masks_.empty() && (setup.clear || setup.pipeline.depth_write != 0)) draw_masks();
    // 2D that keeps a depth of its own, or the depth cleared for it: what glows is tested against the scene's before that.
    if (covers_read_depth_ && (setup.through || setup.clear) && setup.pipeline.depth_write != 0) cover_glow();
    PipelineKey key = setup.pipeline;
    key.shader = shader_state(setup.constants, draw_level_);
    if (setup.soft) key.shader |= kSoftShader;
    const VkPipelineLayout layout = setup.soft ? draw_soft_layout_ : draw_layout_;
    if (gpu_steps_.on) (key.shader & 1u ? drawn_keeping_ : drawn_discarding_) += count / 3u;
    const VkPipeline pipeline = pipeline_for(key);
    const VkSampler sampler = sampler_for(setup.sampler);
    const bool same_texture = bound_.valid && bound_.view == setup.texture && bound_.sampler == sampler;
    const VkDescriptorSet set = same_texture ? bound_.set : descriptor_for(setup.texture, sampler);
    if (vertices.data == nullptr || pipeline == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return;
    const VkDescriptorSet depth = setup.soft ? descriptor_for(rt.depth.view, samplers_[2 | 4]) : VkDescriptorSet{};
    if (setup.soft && depth == VK_NULL_HANDLE) return;
    if (setup.glows && rt.glowing == 0) {
        if (rt.glow_fb == VK_NULL_HANDLE) end_pass(); // the image is made with a command of its own
        if (glow_target(rt)) {
            rt.glowing = ++glows_;
            rt.glow_unmade = true;
        }
    }
    begin_pass(rt, setup.soft);
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    Bound &b = bound_;
    const bool all = !b.valid;
    if (all || b.pipeline != pipeline) {
        api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        b.pipeline = pipeline;
    }
    if (all) { // the target's size: the same for the whole pass
        const VkViewport viewport{0.0f, 0.0f, static_cast<float>(rt.color.width), static_cast<float>(rt.color.height), 0.0f, 1.0f};
        api_.vkCmdSetViewport(cmd, 0, 1, &viewport);
        if (setup.soft) api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &depth, 0, nullptr);
    }
    VkRect2D scissor = setup.scissor;
    scissor.extent.width = std::min<std::uint32_t>(scissor.extent.width, rt.color.width - std::min<std::uint32_t>(rt.color.width, scissor.offset.x));
    scissor.extent.height = std::min<std::uint32_t>(scissor.extent.height, rt.color.height - std::min<std::uint32_t>(rt.color.height, scissor.offset.y));
    if (all || std::memcmp(&b.scissor, &scissor, sizeof scissor) != 0) {
        api_.vkCmdSetScissor(cmd, 0, 1, &scissor);
        b.scissor = scissor;
    }
    if (all || std::memcmp(b.blend_constant, setup.blend_constant, sizeof b.blend_constant) != 0) {
        api_.vkCmdSetBlendConstants(cmd, setup.blend_constant);
        std::memcpy(b.blend_constant, setup.blend_constant, sizeof b.blend_constant);
    }
    if (all || std::memcmp(&b.constants, &setup.constants, sizeof(DrawConstants)) != 0) {
        api_.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                sizeof(DrawConstants), &setup.constants);
        b.constants = setup.constants;
    }
    if (all || b.set != set) {
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, nullptr);
        b.set = set;
        b.view = setup.texture;
        b.sampler = sampler;
    }
    // Bound at the remainder of the offset (0 for vertices allocated at a multiple of their size), drawn from the rest.
    const VkDeviceSize remainder = vertices.offset % sizeof(GpuVertex);
    if (all || b.vertices != vertices.buffer || b.vertex_offset != remainder) {
        api_.vkCmdBindVertexBuffers(cmd, 0, 1, &vertices.buffer, &remainder);
        b.vertices = vertices.buffer;
        b.vertex_offset = remainder;
    }
    b.valid = true;
    api_.vkCmdDraw(cmd, count, 1, static_cast<std::uint32_t>(vertices.offset / sizeof(GpuVertex)), 0);
    if (rt.glowing != 0) cover_later(setup, rt, vertices, count, set);
    ++draws_this_frame_;
}

// Testing aid, as MHF_GL_READBACK: MHF_VK_READBACK=1 copies drawn targets back into guest VRAM after every list, so that
// tests that read pixels (homebrew/getest) can check this renderer too.
static bool reads_back() {
    static const bool on = [] {
        const char *v = std::getenv("MHF_VK_READBACK");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}

void VulkanBackend::flush() {
    draw_batch();
    if (failed_) return;
    if (reads_back()) {
        read_back();
        return;
    }
    // A game that draws a lot without showing it (loading) would grow one frame's commands without end.
    const Frame &f = frames_[static_cast<std::size_t>(current_frame_)];
    if (draws_this_frame_ > 20000 || f.arena.total > (64u << 20u)) {
        have_state_ = false;
        submit(false);
    }
}

// Every target drawn in this flip, written into guest VRAM in its format, one pixel of each scale x scale block (as the
// OpenGL renderer's read back does). Waits for the GPU.
void VulkanBackend::read_back() {
    end_pass();
    struct Copy {
        Target *target;
        Slice out;
    };
    std::vector<Copy> copies;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    for (auto &[address, rt] : targets_) {
        if (rt.last_draw != frame_) continue;
        const Slice out = allocate(static_cast<VkDeviceSize>(rt.color.width) * rt.color.height * 4u, 16);
        if (out.data == nullptr) continue;
        VkBufferImageCopy copy{};
        copy.bufferOffset = out.offset;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {rt.color.width, rt.color.height, 1};
        api_.vkCmdCopyImageToBuffer(cmd, rt.color.image, VK_IMAGE_LAYOUT_GENERAL, out.buffer, 1, &copy);
        copies.push_back({&rt, out});
    }
    barrier(cmd);
    have_state_ = false;
    if (copies.empty() || !submit(true)) return;
    const std::size_t s = static_cast<std::size_t>(scale_);
    for (const Copy &c : copies) {
        const Target &rt = *c.target;
        const std::uint32_t bpp = rt.bytes_per_pixel();
        for (std::uint32_t y = 0; y < rt.height; ++y) {
            std::uint8_t *row = memory_.raw_pointer(0x04000000u + rt.address + y * rt.stride * bpp, rt.width * bpp);
            if (row == nullptr) continue;
            for (std::uint32_t x = 0; x < rt.width; ++x) {
                const std::uint8_t *pixel = c.out.data + ((y * s) * rt.color.width + x * s) * 4u;
                pack_pixel(pixel, rt.format, row + x * bpp);
            }
        }
    }
}

// ---------------------------------------------------------------- transfers

void VulkanBackend::upload_rect(Target &rt, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    w = std::min(w, rt.width > x ? rt.width - x : 0u);
    h = std::min(h, rt.height > y ? rt.height - y : 0u);
    if (w == 0 || h == 0) return;
    drop_glow(rt);
    const std::uint32_t bpp = rt.bytes_per_pixel();
    const Slice staging = allocate(static_cast<VkDeviceSize>(w) * h * 4u, 16);
    if (staging.data == nullptr) return;
    auto *pixels = reinterpret_cast<std::uint32_t *>(staging.data);
    for (std::uint32_t row = 0; row < h; ++row) {
        const std::uint32_t address = 0x04000000u + rt.address + ((y + row) * rt.stride + x) * bpp;
        const std::uint8_t *p = memory_.raw_pointer(address, w * bpp);
        for (std::uint32_t col = 0; col < w; ++col) {
            pixels[static_cast<std::size_t>(row) * w + col] = p != nullptr ? framebuffer_pixel(p + col * bpp, rt.format) : 0u;
        }
    }
    end_pass();
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    if (upload_image_.width < w || upload_image_.height < h) {
        discard_image(upload_image_);
        if (!create_image(std::max(w, 512u), std::max(h, 512u), kColorFormat,
                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, // it has a view
                          VK_IMAGE_ASPECT_COLOR_BIT, upload_image_)) {
            return;
        }
        initialize_layout(cmd, upload_image_.image, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    VkBufferImageCopy copy{};
    copy.bufferOffset = staging.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {w, h, 1};
    api_.vkCmdCopyBufferToImage(cmd, staging.buffer, upload_image_.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    barrier(cmd);
    const std::int32_t s = scale_;
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstSubresource = blit.srcSubresource;
    blit.srcOffsets[1] = {static_cast<std::int32_t>(w), static_cast<std::int32_t>(h), 1};
    blit.dstOffsets[0] = {static_cast<std::int32_t>(x) * s, static_cast<std::int32_t>(y) * s, 0};
    blit.dstOffsets[1] = {static_cast<std::int32_t>(x + w) * s, static_cast<std::int32_t>(y + h) * s, 1};
    api_.vkCmdBlitImage(cmd, upload_image_.image, VK_IMAGE_LAYOUT_GENERAL, rt.color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit,
                        VK_FILTER_NEAREST);
    barrier(cmd);
}

// A rectangle of a render target written into guest RAM at the PSP's resolution, in the target's format: each PSP pixel is
// the average of the scale x scale pixels drawn for it. Waits for the GPU.
void VulkanBackend::copy_to_ram(Target &from, std::uint32_t src, std::uint32_t sx, std::uint32_t sy, std::uint32_t dst,
                                std::uint32_t dst_stride, std::uint32_t dx, std::uint32_t dy, std::uint32_t width,
                                std::uint32_t height) {
    const std::uint32_t bpp = from.bytes_per_pixel();
    const std::uint32_t src_offset = ((src & 0x001FFFFFu) - from.address) / bpp;
    const std::uint32_t fx = src_offset % from.stride + sx, fy = src_offset / from.stride + sy;
    if (fx >= from.width || fy >= from.height) return;
    width = std::min(width, from.width - fx);
    height = std::min(height, from.height - fy);
    const std::uint32_t s = static_cast<std::uint32_t>(scale_);
    const std::uint32_t w = width * s, h = height * s;
    const Slice out = allocate(static_cast<VkDeviceSize>(w) * h * 4u, 16);
    if (out.data == nullptr) return;
    end_pass();
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    VkBufferImageCopy copy{};
    copy.bufferOffset = out.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageOffset = {static_cast<std::int32_t>(fx * s), static_cast<std::int32_t>(fy * s), 0};
    copy.imageExtent = {w, h, 1};
    api_.vkCmdCopyImageToBuffer(cmd, from.color.image, VK_IMAGE_LAYOUT_GENERAL, out.buffer, 1, &copy);
    barrier(cmd);
    have_state_ = false;
    const TimedScope timed(step_times_, kReadback);
    ++step_times_.readbacks;
    if (!submit(true)) return;
    const std::uint8_t *rgba = out.data; // its frame is done, and its arena is not reused before the ring comes round
    const std::uint32_t samples = s * s;
    for (std::uint32_t y = 0; y < height; ++y) {
        std::uint8_t *row = memory_.raw_pointer(dst + ((dy + y) * dst_stride + dx) * bpp, width * bpp);
        if (row == nullptr) continue;
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint32_t sum[4]{};
            for (std::uint32_t j = 0; j < s; ++j) {
                const std::uint8_t *p = rgba + ((static_cast<std::size_t>(y) * s + j) * w + static_cast<std::size_t>(x) * s) * 4u;
                for (std::uint32_t i = 0; i < s; ++i, p += 4) {
                    for (int ch = 0; ch < 4; ++ch) sum[ch] += p[ch];
                }
            }
            const std::uint8_t pixel[4] = {static_cast<std::uint8_t>(sum[0] / samples), static_cast<std::uint8_t>(sum[1] / samples),
                                           static_cast<std::uint8_t>(sum[2] / samples), static_cast<std::uint8_t>(sum[3] / samples)};
            pack_pixel(pixel, from.format, row + x * bpp);
        }
    }
}

void VulkanBackend::block_transfer(std::uint32_t src, std::uint32_t, std::uint32_t sx, std::uint32_t sy, std::uint32_t dst,
                                   std::uint32_t dst_stride, std::uint32_t dx, std::uint32_t dy, std::uint32_t width,
                                   std::uint32_t height, std::uint32_t bpp) {
    if (failed_) return;
    draw_batch();
    have_state_ = false;
    const bool src_vram = (src & 0x0F000000u) == 0x04000000u, dst_vram = (dst & 0x0F000000u) == 0x04000000u;
    Target *from = src_vram ? find_target(src & 0x001FFFFFu, true) : nullptr;
    if (!dst_vram) {
        // Into RAM: the GE already copied the bytes, but out of a framebuffer it has drawn they are stale, since the
        // picture only lives in the render target (the quest-end screen keeps a copy of the last hunting picture so).
        if (from != nullptr && from->bytes_per_pixel() == bpp) copy_to_ram(*from, src, sx, sy, dst, dst_stride, dx, dy, width, height);
        return;
    }
    // A framebuffer already there keeps its format (565, 5551 or 4444 all copy 2 bytes a pixel): target_for would
    // otherwise make it again as 5551 and lose what was drawn in it.
    std::uint32_t format = bpp == 4 ? 3u : 1u;
    if (const auto there = targets_.find(dst & 0x001FFFF0u); there != targets_.end() && there->second.bytes_per_pixel() == bpp) {
        format = there->second.format;
    }
    if (from != nullptr && from->bytes_per_pixel() == bpp) {
        // Framebuffer to framebuffer (or to a texture area): copy on the GPU at full resolution.
        const std::uint32_t src_offset = ((src & 0x001FFFFFu) - from->address) / bpp;
        const std::uint32_t fx = src_offset % from->stride + sx, fy = src_offset / from->stride + sy;
        const std::uint32_t from_address = from->address;
        Target &to = target_for(dst & 0x001FFFF0u, dst_stride, format, dy + height);
        if (failed_ || to.color.image == VK_NULL_HANDLE) return; // it could not be made
        from = find_target(from_address, true); // target_for may have made room by dropping targets
        if (from == nullptr) return;
        to.last_draw = frame_;
        drop_glow(to);
        touched_.insert(to.address);
        end_pass();
        VkImage source = from->color.image;
        if (from == &to) {
            const Image *copy = copy_of(*from); // overlapping copies are undefined: copy the source out first
            if (copy == nullptr) return;
            source = copy->image;
        }
        const std::int32_t s = scale_;
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstSubresource = blit.srcSubresource;
        // Only what both of them hold: cut on one side alone, the blit would stretch the picture.
        if (fx >= from->width || fy >= from->height || dx >= to.width || dy >= to.height) return;
        const std::uint32_t w = std::min({width, from->width - fx, to.width - dx});
        const std::uint32_t h = std::min({height, from->height - fy, to.height - dy});
        if (w == 0 || h == 0) return;
        const auto corner = [s](std::uint32_t x, std::uint32_t y, std::int32_t z) {
            return VkOffset3D{static_cast<std::int32_t>(x) * s, static_cast<std::int32_t>(y) * s, z};
        };
        blit.srcOffsets[0] = corner(fx, fy, 0);
        blit.srcOffsets[1] = corner(fx + w, fy + h, 1);
        blit.dstOffsets[0] = corner(dx, dy, 0);
        blit.dstOffsets[1] = corner(dx + w, dy + h, 1);
        VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
        api_.vkCmdBlitImage(cmd, source, VK_IMAGE_LAYOUT_GENERAL, to.color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit,
                            VK_FILTER_NEAREST);
        barrier(cmd);
        return;
    }
    // CPU-made pixels copied into a framebuffer the GE draws to: bring them into the render target.
    if (Target *to = find_target(dst & 0x001FFFFFu, true)) {
        touched_.insert(to->address);
        const std::uint32_t offset = ((dst & 0x001FFFFFu) - to->address) / to->bytes_per_pixel();
        upload_rect(*to, offset % to->stride + dx, offset / to->stride + dy, width, height);
    }
}

// ---------------------------------------------------------------- presentation

void VulkanBackend::present(std::uint32_t address, std::uint32_t stride, std::uint32_t pixel_format) {
    if (target_failed_) {
        // No memory for a target: the picture shown stays for this flip, and the next one tries again. At half the resolution
        // when the images of before the last change are gone already; until then theirs is what is missing.
        failed_ = target_failed_ = memory_short_ = false;
        finish_flip_work();
        flush_pictures();
        have_state_ = false;
        if (scale_ > 1 && frame_ > scale_frame_ + kOldImages) {
            set_scale(scale_ / 2);
        } else {
            current_ = nullptr;
            setup_.target = nullptr;
            std::erase_if(targets_, [](const auto &t) { return t.second.framebuffer == VK_NULL_HANDLE; });
        }
        flip_.now = nullptr;
        previous_valid_ = false;
        submit(false, false, 0);
        finish_flip();
        return;
    }
    if (failed_) {
        if (!failed_logged_) std::fprintf(stderr, "[vulkan] the renderer stopped after an error: nothing more is shown\n");
        failed_logged_ = true;
        batch_.clear();
        return;
    }
    draw_batch();
    end_pass();
    have_state_ = false;
    flush_pictures(); // pictures of the previous flip that never got their turn
    // Several players' renderers may have found room at once that was there for one, and what is drawn with beside the targets
    // finds none, picture after picture: back to the resolution before, or to half. Not while the last change's old images
    // are still kept.
    if (std::exchange(memory_short_, false) && scale_ > 1 && frame_ > scale_frame_ + kOldImages) {
        const bool just_raised = scale_before_ > 0 && scale_before_ < scale_ && frame_ < scale_frame_ + 300u;
        set_scale(just_raised ? scale_before_ : scale_ / 2);
    }
    if (frame_ == scale_frame_ + kOldImages && smaa_ready_) smaa_failed_ = false; // failed beside the old images: once more
    apply_live_scale();
    const std::uint32_t offset = address & 0x001FFFFFu;
    const Image *picture = nullptr;
    float uv_max[2] = {1, 1};
    Target *drawn = nullptr;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    const auto it = targets_.find(offset);
    // A target the GE drew since the last flip (or the one before) shows what the game rendered; otherwise the CPU
    // made this screen (movies, loading screens), so show guest memory.
    if (it != targets_.end() && it->second.last_draw + 1 >= frame_) {
        drawn = &it->second;
        hud_.shown(offset); // the HUD is sized on the screens the game shows (two or three, in turn)
        picture = &drawn->color;
        uv_max[0] = 480.0f / static_cast<float>(drawn->width);
        uv_max[1] = 272.0f / static_cast<float>(drawn->height);
    } else {
        const std::uint32_t bpp = pixel_format == 3 ? 4u : 2u;
        const std::uint32_t minimum_stride =
            (address & 0x0F000000u) == 0x04000000u || (address & 0x0F000000u) == 0x08000000u ? 480u : 512u;
        stride = std::max(stride, minimum_stride);
        const std::size_t needed = static_cast<std::size_t>(stride) * 271u * bpp + 480u * bpp;
        const Slice staging = memory_.contains(address, needed) ? allocate(480u * 272u * 4u, 16) : Slice{};
        if (staging.data != nullptr) {
            const std::uint8_t *base = memory_.raw_pointer(address, needed);
            auto *pixels = reinterpret_cast<std::uint32_t *>(staging.data);
            for (std::uint32_t y = 0; y < 272; ++y) {
                for (std::uint32_t x = 0; x < 480; ++x) pixels[y * 480u + x] = framebuffer_pixel(base + (y * stride + x) * bpp, pixel_format);
            }
            if (display_image_.image == VK_NULL_HANDLE &&
                create_image(480, 272, kColorFormat,
                             VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                             VK_IMAGE_ASPECT_COLOR_BIT, display_image_)) {
                initialize_layout(cmd, display_image_.image, VK_IMAGE_ASPECT_COLOR_BIT);
            }
            if (display_image_.image != VK_NULL_HANDLE) {
                barrier(cmd); // the last picture shown from it is done
                VkBufferImageCopy copy{};
                copy.bufferOffset = staging.offset;
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageExtent = {480, 272, 1};
                api_.vkCmdCopyBufferToImage(cmd, staging.buffer, display_image_.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
                barrier(cmd);
                picture = &display_image_;
            }
        }
    }
    if (!flames_.empty() && drawn != nullptr && screen_sized(*drawn)) draw_flames(*drawn, fire_view_); // no 2D followed
    // A picture whose 3D no 2D followed has not had its SMAA yet (in-between pictures get theirs there too).
    if (drawn != nullptr && live_->smaa.load(std::memory_order_relaxed) && smaa_scene_frame_ == frame_ &&
        smaa_done_frame_ != frame_ && smaa_scene_address_ == drawn->address && screen_sized(*drawn)) {
        smaa_done_frame_ = frame_;
        apply_smaa(*drawn);
    }
    copy_shown_to_vram(drawn);
    shadow_quality_due_ = (shadow_ready_ || shadow_no_maps_) && live_->shadow.load(std::memory_order_relaxed) && shadow_->quality_change_due();
    // One black flip between two pictures is only a flash: the last picture stays for it. The next flip is shown whatever it is,
    // so nothing comes later than it would, and what stays black is black a flip on.
    if (drawn != nullptr && bridge_black_ && hud_.cut_to_black() && touched_.count(drawn->address) == 0) {
        if (hud_.logging()) std::fprintf(stderr, "[vulkan] flip %llu: black after a picture, which stays for it\n", static_cast<unsigned long long>(frame_));
        if (interpolate_) {
            finish_flip_work();
            previous_valid_ = false;
            last_flip_ = Clock::now();
        }
        submit(false);
        finish_flip();
        apply_live_fps();
        return;
    }
    // Widescreen: a picture with 3D in it is stretched to the view's shape; the rest keeps the PSP's.
    picture_aspect_ = hud_.picture_aspect(drawn != nullptr);
    const Image *glow = drawn != nullptr && drawn->glowing != 0 ? &drawn->glow : nullptr;
    if (interpolate_) {
        if (drawn == nullptr) ++pacing_totals_[PacingEvent::NoRenderTarget];
        // Before the shadows' maps change, one flip without in-between pictures: they would be drawn during the next one, whose
        // new maps have nothing of theirs.
        const bool alone = drawn == nullptr || shadow_quality_due_;
        if (alone || !present_interpolated(*drawn, uv_max)) show(picture, uv_max[0], uv_max[1], picture_aspect_, glow);
        if (alone) previous_valid_ = false;
    } else {
        ++pacing_totals_[PacingEvent::Disabled];
        show(picture, uv_max[0], uv_max[1], picture_aspect_, glow);
    }
    finish_flip();
    apply_live_fps(); // after the flip: the next one is the first recorded for the new rate
}

// Some games read the picture on screen with the CPU (Freedom Unite's quest rewards use the last hunting picture). The
// picture shown is copied back into its framebuffer at 480x272, read once the GPU is done with it, so drawing never
// waits; each framebuffer every fourth flip at most (as the OpenGL renderer does).
void VulkanBackend::copy_shown_to_vram(Target *shown) {
    // The testing aid has written it already, one pixel of each block where this takes their mean: written by both, what is in
    // memory would depend on when the GPU is done.
    if (reads_back()) return;
    constexpr std::uint32_t kWidth = 480, kHeight = 272;
    if (pending_readback_.active) {
        bool done = false;
        for (const Frame &f : frames_) {
            if (f.serial == pending_readback_.serial) done = !f.submitted || api_.vkGetFenceStatus(dev_, f.fence) == VK_SUCCESS;
        }
        if (serial_ > pending_readback_.serial + kFrames) done = true; // its frame has been reused: long done
        if (!done) return;
        const PendingReadback p = pending_readback_;
        pending_readback_.active = false;
        // Copied whole first: where no memory is both coherent and cached, as with some integrated graphics, it is read very slowly.
        pixels_.resize(std::size_t{kWidth} * kHeight);
        auto *const rgba = reinterpret_cast<std::uint8_t *>(pixels_.data());
        copy_mapped(rgba, readback_buffer_.mapped, static_cast<std::size_t>(p.width) * p.height * 4u);
        const std::uint32_t bpp = p.format == 3 ? 4u : 2u;
        for (std::uint32_t y = 0; y < p.height; ++y) {
            std::uint8_t *row = memory_.raw_pointer(0x04000000u + p.address + y * p.stride * bpp, p.width * bpp);
            if (row == nullptr) continue;
            pack_row(rgba + static_cast<std::size_t>(y) * p.width * 4u, p.format, row, p.width);
        }
    }
    if (shown == nullptr || (shown->copied != 0 && frame_ + 1 - shown->copied < 4)) return;
    shown->copied = frame_ + 1;
    const std::uint32_t width = std::min(kWidth, shown->width), height = std::min(kHeight, shown->height);
    const std::int32_t s = scale_;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstSubresource = blit.srcSubresource;
    blit.srcOffsets[1] = {static_cast<std::int32_t>(width) * s, static_cast<std::int32_t>(height) * s, 1};
    blit.dstOffsets[1] = {static_cast<std::int32_t>(width), static_cast<std::int32_t>(height), 1};
    api_.vkCmdBlitImage(cmd, shown->color.image, VK_IMAGE_LAYOUT_GENERAL, readback_image_.image, VK_IMAGE_LAYOUT_GENERAL, 1,
                        &blit, VK_FILTER_LINEAR);
    barrier(cmd);
    VkBufferImageCopy copy{};
    copy.bufferRowLength = width;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    api_.vkCmdCopyImageToBuffer(cmd, readback_image_.image, VK_IMAGE_LAYOUT_GENERAL, readback_buffer_.buffer, 1, &copy);
    barrier(cmd);
    pending_readback_ = {true, serial_ + 1, shown->address, shown->stride, shown->format, width, height};
}

// Debugging: MHF_VK_BURST=<folder>: once <folder>/go exists, the next MHF_VK_BURST_COUNT (120) pictures as they are shown, at
// a quarter of their size each way, kept in memory and written at the end as b_<n>_<moment, 100 the flip>_<microseconds>.ppm.
// In split screen every view takes its own, all at once: _v<number of the renderer> at the end of their names.
// Unlike MHF_VK_DUMP it does not hold the game up: what only happens at full speed shows, and the dump's own pauses do not.
void VulkanBackend::burst(const Image &picture, std::uint32_t width, std::uint32_t height) {
    static const char *folder = std::getenv("MHF_VK_BURST");
    if (folder == nullptr || burst_done_ || failed_) return;
    static const std::size_t count = std::getenv("MHF_VK_BURST_COUNT") ? std::strtoull(std::getenv("MHF_VK_BURST_COUNT"), nullptr, 10) : 120u;
    static const std::string gate = std::string(folder) + "/go";
    // MHF_VK_BURST_SMALLER=<n>: 1/n of the width and height (4, made for 4K; 1 keeps every pixel of a small picture).
    static const auto smaller = static_cast<std::uint32_t>(std::clamp(std::getenv("MHF_VK_BURST_SMALLER") ? std::atoi(std::getenv("MHF_VK_BURST_SMALLER")) : 4, 1, 16));
    const std::uint32_t w = width / smaller, h = height / smaller;
    const VkDeviceSize each = static_cast<VkDeviceSize>(w) * h * 4u;
    if (burst_taken_.empty()) {
        std::error_code ec;
        static const std::uint64_t first = std::getenv("MHF_VK_BURST_RUN") && std::getenv("MHF_VK_BURST_EVERY")
                                               ? std::max(1ull, std::strtoull(std::getenv("MHF_VK_BURST_EVERY"), nullptr, 10)) : 8u;
        if (shown_ % first != 0 || !std::filesystem::exists(gate, ec)) return;
        if (burst_buffer_.buffer != VK_NULL_HANDLE) {
            // another round: the same room again
        } else if (!create_image(w, h, kColorFormat, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, burst_small_) ||
            !create_buffer(each * count, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, burst_buffer_)) {
            std::fprintf(stderr, "[vulkan] burst: no memory for it\n");
            burst_done_ = true;
            return;
        }
        if (burst_round_ == 0) initialize_layout(frames_[static_cast<std::size_t>(current_frame_)].main, burst_small_.image, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    if (burst_taken_.empty()) std::fprintf(stderr, "[burst] begins at picture %llu\n", static_cast<unsigned long long>(shown_)); // for the logs that go by it
    if (burst_taken_.size() < count) {
        // MHF_VK_BURST_EVERY=<n>: every nth picture, for a walk instead of a moment.
        static const std::uint64_t every = std::getenv("MHF_VK_BURST_EVERY") ? std::max(1ull, std::strtoull(std::getenv("MHF_VK_BURST_EVERY"), nullptr, 10)) : 1u;
        // MHF_VK_BURST_RUN=<n>: that many in a row each time (their neighbours tell flicker from motion).
        static const std::uint64_t run = std::getenv("MHF_VK_BURST_RUN") ? std::max(1ull, std::strtoull(std::getenv("MHF_VK_BURST_RUN"), nullptr, 10)) : 1u;
        if (!burst_taken_.empty() && shown_ % every >= run) return;
        if (every > 1u && run > 1u && shown_ % every == 0) std::fprintf(stderr, "[burst] %zu\n", burst_written_ + burst_taken_.size());
        if (burst_small_.width != w || burst_small_.height != h) return;
        VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
        barrier(cmd);
        VkImageBlit blit{};
        blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.srcOffsets[1] = {static_cast<std::int32_t>(width), static_cast<std::int32_t>(height), 1};
        blit.dstOffsets[1] = {static_cast<std::int32_t>(w), static_cast<std::int32_t>(h), 1};
        // MHF_VK_BURST_AT=<x>,<y>: that corner's part in full detail instead of the whole picture made smaller (which hides
        // what shimmers in single pixels).
        static const char *part = std::getenv("MHF_VK_BURST_AT");
        if (int x = 0, y = 0; part != nullptr && std::sscanf(part, "%d,%d", &x, &y) == 2) {
            x = std::clamp(x, 0, static_cast<int>(width - w));
            y = std::clamp(y, 0, static_cast<int>(height - h));
            blit.srcOffsets[0] = {x, y, 0};
            blit.srcOffsets[1] = {x + static_cast<std::int32_t>(w), y + static_cast<std::int32_t>(h), 1};
        }
        api_.vkCmdBlitImage(cmd, picture.image, VK_IMAGE_LAYOUT_GENERAL, burst_small_.image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
        barrier(cmd);
        VkBufferImageCopy copy{};
        copy.bufferOffset = each * burst_taken_.size();
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {w, h, 1};
        api_.vkCmdCopyImageToBuffer(cmd, burst_small_.image, VK_IMAGE_LAYOUT_GENERAL, burst_buffer_.buffer, 1, &copy);
        barrier(cmd);
        burst_taken_.emplace_back(dump_phase_ < 0.0f ? 999 : static_cast<int>(std::lround(dump_phase_ * 100.0f)),
                                  std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count());
        return;
    }
    // MHF_VK_BURST_ROUNDS=<n>: as many times over, each written out before the next, by a thread of its own: the game goes on.
    static const int rounds = std::getenv("MHF_VK_BURST_ROUNDS") ? std::atoi(std::getenv("MHF_VK_BURST_ROUNDS")) : 1;
    if (!burst_writer_.joinable()) {
        submit(true); // and wait: the last ones are in the buffer then
        burst_writing_ = true;
        static std::atomic<int> renderers{};
        if (live_ != nullptr && live_->views.load(std::memory_order_relaxed) > 1 && burst_view_ == 0) burst_view_ = ++renderers;
        burst_writer_ = std::thread([this, w, h, each, taken = burst_taken_, from = burst_written_, seen_by = burst_view_ == 0 ? std::string() : "_v" + std::to_string(burst_view_)] {
            std::vector<std::uint8_t> row(static_cast<std::size_t>(w) * 3u);
            for (std::size_t n = 0; n < taken.size(); ++n) {
                char name[64];
                std::snprintf(name, sizeof name, "/b_%04zu_%03d_%07.0f.ppm", from + n, taken[n].first, (taken[n].second - taken[0].second) * 1000.0);
                std::string path = std::string(folder) + name;
                path.insert(path.size() - 4u, seen_by);
                std::FILE *out = std::fopen(path.c_str(), "wb");
                if (out == nullptr) break;
                std::fprintf(out, "P6\n%u %u\n255\n", w, h);
                const std::uint8_t *p = burst_buffer_.mapped + each * n;
                for (std::uint32_t y = 0; y < h; ++y) {
                    for (std::uint32_t x = 0; x < w; ++x, p += 4) std::copy(p, p + 3, row.data() + static_cast<std::size_t>(x) * 3u);
                    std::fwrite(row.data(), 1, row.size(), out);
                }
                std::fclose(out);
            }
            burst_writing_ = false;
        });
        return;
    }
    if (burst_writing_) return;
    burst_writer_.join();
    std::fprintf(stderr, "[vulkan] burst: %zu pictures written\n", burst_taken_.size());
    burst_done_ = ++burst_round_ >= rounds;
    burst_written_ += burst_taken_.size();
    burst_taken_.clear();
    if (burst_done_) {
        destroy_buffer(burst_buffer_);
        destroy_image(burst_small_);
    }
}

// Debugging: MHF_VK_DUMP=<folder> writes every MHF_VK_DUMP_EVERY-th picture shown (default 60) as vk_<n>_<p>.ppm, at
// the internal resolution, p the picture's moment between two flips in hundredths (100 the flip; 999 when not paced).
// MHF_VK_DUMP_FROM and MHF_VK_DUMP_COUNT keep to a stretch of pictures (pictures shown, about 120 a second). Waits
// for the GPU. Finds what the pictures between show and the flips do not (tools/temporal_check.py).
void VulkanBackend::dump(const Image &picture, std::uint32_t w, std::uint32_t h) {
    static const char *folder = std::getenv("MHF_VK_DUMP");
    static const unsigned long every = [] {
        const char *v = std::getenv("MHF_VK_DUMP_EVERY");
        return v != nullptr ? std::max(1ul, std::strtoul(v, nullptr, 10)) : 60ul;
    }();
    static const unsigned long long from = std::getenv("MHF_VK_DUMP_FROM") ? std::strtoull(std::getenv("MHF_VK_DUMP_FROM"), nullptr, 10) : 0ull;
    static const unsigned long long count = std::getenv("MHF_VK_DUMP_COUNT") ? std::strtoull(std::getenv("MHF_VK_DUMP_COUNT"), nullptr, 10) : ~0ull;
    // MHF_SUSPECTS with MHF_VK_DUMP: only the pictures of flips found suspect (the first 40).
    static const bool suspects = std::getenv("MHF_SUSPECTS") != nullptr;
    static unsigned dumped = 0;
    static const char *gate = std::getenv("MHF_VK_DUMP_GATE");
    if (folder == nullptr) return;
    if (gate != nullptr && dump_gate_at_ == 0) {
        std::error_code error;
        if (!std::filesystem::exists(gate, error)) return;
        dump_gate_at_ = shown_ + 1;
        even_pictures_ = std::getenv("MHF_VK_DUMP_EVEN") != nullptr;
    }
    if (suspects) {
        const std::uint64_t label = replay_.suspect_label.load();
        if (label == 0 || shown_ + 1 < label || shown_ + 1 >= label + 4u || dumped >= 40u) return;
        ++dumped;
    } else if ((shown_ + 1) % every != 0 || shown_ + 1 < dump_gate_at_ + from || shown_ + 1 - dump_gate_at_ - from >= count) {
        return;
    }
    static const bool made = [] {
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        return true;
    }();
    (void)made;
    w = std::min(w, picture.width);
    h = std::min(h, picture.height);
    const Slice out = allocate(static_cast<VkDeviceSize>(w) * h * 4u, 16);
    if (out.data == nullptr) return;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    VkBufferImageCopy copy{};
    copy.bufferOffset = out.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {w, h, 1};
    api_.vkCmdCopyImageToBuffer(cmd, picture.image, VK_IMAGE_LAYOUT_GENERAL, out.buffer, 1, &copy);
    barrier(cmd);
    if (!submit(true)) return;
    char path[1024];
    const int phase = dump_phase_ < 0.0f ? 999 : static_cast<int>(std::lround(dump_phase_ * 100.0f));
    std::snprintf(path, sizeof path, "%s/vk_%06llu_%03d.ppm", folder, static_cast<unsigned long long>(shown_ + 1), phase);
    if (std::FILE *f = std::fopen(path, "wb")) {
        std::fprintf(f, "P6\n%u %u\n255\n", w, h);
        std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * 3u);
        for (std::uint32_t y = 0; y < h; ++y) {
            const std::uint8_t *line = out.data + static_cast<std::size_t>(y) * w * 4u;
            for (std::uint32_t x = 0; x < w; ++x) std::memcpy(&rgb[x * 3u], line + x * 4u, 3);
            std::fwrite(rgb.data(), 1, rgb.size(), f);
        }
        std::fclose(f);
    }
}

// Puts a picture in the window (vk::Presenter): letterboxed to the PSP's 480:272, with the overlay (system dialogs, the
// menu) on top.
// Called by the GE worker while the menu is up and no picture came (next_wakeup): the last picture again, with the menu
// over it.
void VulkanBackend::redraw_menu() {
    if (failed_) return;
    const Image *picture = nullptr;
    if (last_picture_.view != VK_NULL_HANDLE) {
        for (const auto &[address, rt] : targets_) {
            if (rt.color.view == last_picture_.view) picture = &rt.color;
        }
        for (const Image &slot : slots_) {
            if (slot.view == last_picture_.view) picture = &slot;
        }
        if (display_image_.view == last_picture_.view) picture = &display_image_;
    }
    if (picture == nullptr) { // gone with a change of the resolution: what is on screen stays until the game's next picture
        last_show_ = Clock::now();
        return;
    }
    redraw_only_ = true;
    show(picture, last_picture_.uv_max[0], last_picture_.uv_max[1], last_picture_.aspect);
    redraw_only_ = false;
}

// Puts a picture made on the CPU (premultiplied RGBA) into `image`, made again when its size changes.
bool VulkanBackend::upload_picture(Image &image, const std::uint32_t *pixels, std::uint32_t w, std::uint32_t h) {
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    const Slice staging = allocate(static_cast<VkDeviceSize>(w) * h * 4u, 16);
    if (image.width != w || image.height != h) {
        discard_image(image);
        if (create_image(w, h, kColorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, image)) {
            initialize_layout(cmd, image.image, VK_IMAGE_ASPECT_COLOR_BIT);
        }
    }
    if (staging.data == nullptr || image.image == VK_NULL_HANDLE) return false;
    std::memcpy(staging.data, pixels, static_cast<std::size_t>(w) * h * 4u);
    barrier(cmd);
    VkBufferImageCopy copy{};
    copy.bufferOffset = staging.offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {w, h, 1};
    api_.vkCmdCopyBufferToImage(cmd, staging.buffer, image.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    barrier(cmd);
    return true;
}

// The fps counter, white with a black outline as the game's own text, in the top right corner of the window (of the
// player's part of it in split screen), as GlBackend::draw_fps draws it. False while there is no figure yet.
bool VulkanBackend::draw_fps(VkExtent2D window, vk::PictureTarget::Layer &layer) {
    // Of the PSP's 480 x 272: above the figures the game has in that corner (the zenny in its shops), from y 9 down.
    constexpr int kWidth = 44, kHeight = 10;
    constexpr float kSize = 7.5f, kMargin = 4.0f, kTop = 1.5f, kOutline = 0.6f;
    const int value = fps_.value();
    const float scale = std::min(static_cast<float>(window.width) / 480.0f, static_cast<float>(window.height) / 272.0f);
    if (value < 0 || scale <= 0.0f) return false;
    if (value != fps_drawn_ || scale != fps_scale_ || fps_image_.image == VK_NULL_HANDLE) {
        if (!fps_painter_) fps_painter_ = std::make_unique<overlay::Painter>(live_->font_folder);
        const int w = static_cast<int>(std::ceil(kWidth * scale)), h = static_cast<int>(std::ceil(kHeight * scale));
        overlay::Painter &p = *fps_painter_;
        const std::string text = std::to_string(value) + " FPS";
        p.begin(fps_pixels_, w, h, scale);
        const float x = kWidth - kMargin - p.measure(text, kSize, true), y = kTop + kSize * 0.75f;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (dx != 0 || dy != 0)
                    p.text(x + static_cast<float>(dx) * kOutline, y + static_cast<float>(dy) * kOutline, text, kSize, overlay::kBlack, 0.8f, true);
        p.text(x, y, text, kSize, overlay::kWhite, 1.0f, true);
        p.end();
        if (!upload_picture(fps_image_, fps_pixels_.data(), static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h))) return false;
        fps_drawn_ = value;
        fps_scale_ = scale;
    }
    const std::uint32_t w = std::min(fps_image_.width, window.width), h = std::min(fps_image_.height, window.height);
    layer.set = descriptor_for(fps_image_.view, samplers_[1 | 2 | 4]);
    layer.aspect = static_cast<float>(w) / static_cast<float>(h);
    layer.alpha = 1.0f;
    layer.area = {{static_cast<std::int32_t>(window.width - w), 0}, {w, h}};
    return true;
}

bool VulkanBackend::draw_note(VkExtent2D window, vk::PictureTarget::Layer &layer) {
    constexpr float kSize = 6.0f, kLine = 7.5f, kMargin = 4.0f, kOutline = 0.5f, kMost = 230.0f; // of the PSP's 480 x 272
    const float scale = std::min(static_cast<float>(window.width) / 480.0f, static_cast<float>(window.height) / 272.0f);
    if (*run_note_ == 0 || scale <= 0.0f) return false;
    if (scale != note_scale_ || note_image_.image == VK_NULL_HANDLE) {
        if (!fps_painter_) fps_painter_ = std::make_unique<overlay::Painter>(live_->font_folder);
        std::vector<std::string> lines(1);
        for (const char *c = run_note_; *c != 0; ++c) {
            if (*c != '|') lines.back() += *c;
            else if (lines.size() < 5) lines.emplace_back();
            else break;
        }
        const int w = static_cast<int>(std::ceil(kMost * scale)), h = static_cast<int>(std::ceil((kLine * static_cast<float>(lines.size()) + kMargin) * scale));
        overlay::Painter &p = *fps_painter_;
        std::vector<std::uint32_t> pixels;
        p.begin(pixels, w, h, scale);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const float y = kSize + kLine * static_cast<float>(i);
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    if (dx != 0 || dy != 0)
                        p.text(kMargin + static_cast<float>(dx) * kOutline, y + static_cast<float>(dy) * kOutline, lines[i], kSize, overlay::kBlack, 0.7f, true);
            p.text(kMargin, y, lines[i], kSize, overlay::kWhite, i == 0 ? 1.0f : 0.85f, true);
        }
        p.end();
        if (!upload_picture(note_image_, pixels.data(), static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h))) return false;
        note_scale_ = scale;
    }
    const std::uint32_t w = std::min(note_image_.width, window.width), h = std::min(note_image_.height, window.height);
    layer.set = descriptor_for(note_image_.view, samplers_[1 | 2 | 4]);
    layer.aspect = static_cast<float>(w) / static_cast<float>(h);
    layer.alpha = 0.85f;
    layer.area = {{0, static_cast<std::int32_t>(window.height - h)}, {w, h}};
    return true;
}

void VulkanBackend::RunFigures::end_action(Clock::time_point now) {
    const double seconds = std::chrono::duration<double>(now - action_since).count();
    if (action != 0 && action_pictures > 0 && seconds > 0.0) {
        std::fprintf(stderr, "[arena] at %.1f s monster %u action %u/%u: %.2f s, %.1f pictures/s, %d late, longest %.1f ms, gpu %.1f ms, %d unblended\n",
                     std::chrono::duration<double>(action_since - start).count(), action >> 16u, action & 255u, action >> 8u & 255u, seconds, action_pictures / seconds, action_late, action_gap_ms,
                     action_gpu_ms, action_unblended);
    }
    action = test_action.load(std::memory_order_relaxed);
    action_since = now;
    action_pictures = action_late = action_unblended = 0;
    action_gap_ms = action_gpu_ms = 0.0;
}

void VulkanBackend::RunFigures::shown(Clock::time_point now) {
    if (since && now - *last > std::chrono::seconds{1}) action = 0; // loading: not the action's
    if (action != test_action.load(std::memory_order_relaxed)) end_action(now);
    if (!since || now - *last > std::chrono::seconds{1}) { // the first, or the game was loading
        since = last = now;
        pictures = 0;
        gap_ms = 0.0;
        return;
    }
    ++pictures;
    const double gap = std::chrono::duration<double, std::milli>(now - *last).count();
    gap_ms = std::max(gap_ms, gap);
    times[timed++ % times.size()] = static_cast<float>(gap);
    ++action_pictures;
    if (gap > 12.5) ++action_late;
    action_gap_ms = std::max(action_gap_ms, gap);
    last = now;
    const double seconds = std::chrono::duration<double>(now - *since).count();
    if (seconds < 0.5) return;
    value = static_cast<int>(std::lround(pictures / seconds));
    halves[count++ % halves.size()] = value;
    const int fewest = *std::min_element(halves.begin(), halves.begin() + static_cast<std::ptrdiff_t>(std::min(count, halves.size())));
    char text[160];
    std::snprintf(text, sizeof text, "%d FPS   min 10 s: %d   Lücke %.1f ms   GPU %.1f ms   ungeglättet %d", value, fewest, gap_ms, gpu_ms, unblended);
    line = text;
    if (action != 0) {
        // MHF_MONSTER_NAMES=<number=name;number=name>, "_" for a space: the name instead of the number.
        static const std::string names = [] {
            const char *e = std::getenv("MHF_MONSTER_NAMES");
            std::string all = ";" + std::string(e != nullptr ? e : "") + ";";
            std::ranges::replace(all, '_', ' ');
            return all;
        }();
        std::string name = "Monster " + std::to_string(action >> 16u);
        const std::string key = ";" + std::to_string(action >> 16u) + "=";
        if (const std::size_t at = names.find(key); at != std::string::npos)
            name = names.substr(at + key.size(), names.find(';', at + key.size()) - at - key.size());
        std::snprintf(text, sizeof text, "   %.60s  %u/%u", name.c_str(), action & 255u, action >> 8u & 255u);
        line += text;
    }
    since = now;
    pictures = 0;
    gap_ms = gpu_ms = 0.0;
    unblended = 0;
}

bool VulkanBackend::draw_figures(VkExtent2D window, vk::PictureTarget::Layer &layer) {
    constexpr float kSize = 6.0f, kLine = 8.5f, kMargin = 4.0f, kOutline = 0.5f, kMost = 260.0f, kGraph = 20.0f; // as draw_note's
    const float scale = std::min(static_cast<float>(window.width) / 480.0f, static_cast<float>(window.height) / 272.0f);
    if (run_figures_.line.empty() || scale <= 0.0f || note_image_.image == VK_NULL_HANDLE) return false;
    if (scale != figures_scale_ || run_figures_.line != run_figures_.drawn || figures_image_.image == VK_NULL_HANDLE) {
        if (!fps_painter_) fps_painter_ = std::make_unique<overlay::Painter>(live_->font_folder);
        const int w = static_cast<int>(std::ceil(kMost * scale)), h = static_cast<int>(std::ceil((kLine + kGraph) * scale));
        overlay::Painter &p = *fps_painter_;
        p.begin(figures_pixels_, w, h, scale);
        for (const float d : {-kOutline, kOutline}) p.text(kMargin + d, kSize + d, run_figures_.line, kSize, overlay::kBlack, 0.8f, true);
        p.text(kMargin, kSize, run_figures_.line, kSize, overlay::kWhite, 1.0f, true);
        p.end();
        const int top = static_cast<int>(kLine * scale), tall = h - top - 1, left = static_cast<int>(kMargin * scale);
        const int bar = std::max(1, static_cast<int>(0.75f * scale / 2.0f));
        constexpr float kFull = 33.4f; // ms, the graph's height
        const auto fill = [&](int x0, int y0, int x1, int y1, std::uint32_t color) {
            for (int y = std::max(y0, 0); y < std::min(y1, h); ++y)
                for (int x = std::max(x0, 0); x < std::min(x1, w); ++x) figures_pixels_[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] = color;
        };
        const int right = left + bar * static_cast<int>(run_figures_.times.size());
        fill(left, top, right, h, 0x90000000u);
        for (std::size_t i = 0; i < run_figures_.times.size(); ++i) { // the oldest at the left
            const float ms = run_figures_.times[(run_figures_.timed + i) % run_figures_.times.size()];
            const int high = static_cast<int>(std::min(ms / kFull, 1.0f) * static_cast<float>(tall)), x = left + bar * static_cast<int>(i);
            fill(x, h - high, x + bar, h, ms < 12.5f ? 0xFF50D050u : ms < 20.9f ? 0xFF30D0FFu : 0xFF4040FFu);
        }
        for (const float ms : {8.33f, 16.67f}) {
            const int y = h - static_cast<int>(ms / kFull * static_cast<float>(tall));
            fill(left, y, right, y + 1, 0xFFFFFFFFu);
        }
        if (!upload_picture(figures_image_, figures_pixels_.data(), static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h))) return false;
        run_figures_.drawn = run_figures_.line;
        figures_scale_ = scale;
    }
    const std::uint32_t above = std::min(note_image_.height, window.height);
    const std::uint32_t w = std::min(figures_image_.width, window.width), h = std::min(figures_image_.height, window.height - above);
    if (h == 0) return false;
    layer.set = descriptor_for(figures_image_.view, samplers_[1 | 2 | 4]);
    layer.aspect = static_cast<float>(w) / static_cast<float>(h);
    layer.alpha = 1.0f;
    layer.area = {{0, static_cast<std::int32_t>(window.height - above - h)}, {w, h}};
    return true;
}

void VulkanBackend::show(const Image *picture, float uv_max_x, float uv_max_y, float aspect, const Image *glow) {
    // In-between pictures are shown from tick(), between two display lists or between two drawing commands of one:
    // what the game drew may still be in an open render pass, which must end before the picture is copied or the
    // window's pass begins. The batch being gathered stays open (present() draws it first): cut in two, it would no
    // longer pair with the same batch of the other flip.
    end_pass();
    draw_masks();
    cover_glow();
    gpu_step(kGpuDrawing);
    last_show_ = Clock::now(); // also when nothing can be shown: the menu is tried again a refresh later
    last_picture_ = {picture != nullptr ? picture->view : VkImageView{}, {uv_max_x, uv_max_y}, aspect};
    if (picture != nullptr) {
        burst(*picture, static_cast<std::uint32_t>(std::lround(uv_max_x * static_cast<float>(picture->width))),
              static_cast<std::uint32_t>(std::lround(uv_max_y * static_cast<float>(picture->height))));
        dump(*picture, static_cast<std::uint32_t>(std::lround(uv_max_x * static_cast<float>(picture->width))),
             static_cast<std::uint32_t>(std::lround(uv_max_y * static_cast<float>(picture->height))));
    }
    ++shown_;
    if (effects_share_ > 0.0f) tell_glow();
    step_times_.report();
    if (gpu_times_.on) gpu_times_.report();
    if (gpu_steps_.on) gpu_steps_.report();
    lab_turn();
    // What putting a picture on the window costs (MHF_INTERP_LOG): all of it, and the swapchain's acquire and present.
    struct Cost {
        interpolation::PictureCost &cost;
        Clock::time_point start = Clock::now();
        double swap_us = 0.0;
        ~Cost() {
            cost.show_us += std::chrono::duration<double, std::micro>(Clock::now() - start).count();
            cost.swap_us += swap_us;
            ++cost.shows;
        }
    } cost{cost_};
    const auto show_start = Clock::now();
    Frame &f = frames_[static_cast<std::size_t>(current_frame_)];
    std::uint32_t index = 0;
    bool acquired = false;
    if (target_ != nullptr) {
        const TimedScope timed(step_times_, kAcquire);
        const auto start = Clock::now();
        acquired = target_->acquire(f.acquired, index);
        cost.swap_us += std::chrono::duration<double, std::micro>(Clock::now() - start).count();
    }
    if (!acquired) {
        if (live_->frame_pacing.active()) ++pacing_totals_[PacingEvent::NonInterpolatedSwapFailed];
        submit(false); // off screen, or the window is minimized, say: draw on, show nothing
        return;
    }
    // Overlay: uploaded when it changed.
    if (overlay_ != nullptr) {
        std::lock_guard lock(overlay_->mutex);
        if (overlay_->generation != overlay_generation_) {
            overlay_generation_ = overlay_->generation;
            if (overlay_->visible && !overlay_visible_) overlay_shown_at_ = Clock::now();
            overlay_visible_ = overlay_->visible && overlay_->width > 0;
            if (overlay_visible_) {
                const std::uint32_t w = static_cast<std::uint32_t>(overlay_->width), h = static_cast<std::uint32_t>(overlay_->height);
                if (!upload_picture(overlay_image_, overlay_->pixels.data(), w, h)) overlay_visible_ = false;
            }
        }
    }
    bool menu = false;
    if (overlay_ != nullptr) {
        std::lock_guard lock(overlay_->mutex);
        menu = overlay_->continuous;
    }
    vk::PictureTarget::Layer layers[6];
    std::size_t count = 0;
    if (picture != nullptr) {
        const VkExtent2D window = target_->extent();
        // A picture that does not fill the view: over what its own edges give beside it, not over black.
        if (const Image *beside = menu ? nullptr : sides(*picture, uv_max_x, uv_max_y, aspect, window); beside != nullptr) {
            vk::PictureTarget::Layer &under = layers[count++];
            under.set = descriptor_for(beside->view, samplers_[1 | 2 | 4]);
            under.aspect = static_cast<float>(window.width) / static_cast<float>(window.height);
        }
        vk::PictureTarget::Layer &layer = layers[count++];
        // The menu is open: the whole view shows the game running behind it, blurred and darkened (cropped to its shape).
        const Image *blurred = menu ? blur(*picture, uv_max_x, uv_max_y, aspect, window) : nullptr;
        if (blurred != nullptr) {
            layer.set = descriptor_for(blurred->view, samplers_[1 | 2 | 4]);
            layer.aspect = static_cast<float>(window.width) / static_cast<float>(window.height);
        } else {
            layer.set = descriptor_for(picture->view, samplers_[1 | 2 | 4]);
            layer.uv_max[0] = uv_max_x;
            layer.uv_max[1] = uv_max_y;
            layer.aspect = aspect;
            if (glow != nullptr) layer.glow = descriptor_for(glow->view, samplers_[1 | 2 | 4]);
        }
    }
    if (overlay_visible_) {
        vk::PictureTarget::Layer &layer = layers[count++];
        layer.set = descriptor_for(overlay_image_.view, samplers_[1 | 2 | 4]);
        {
            std::lock_guard lock(overlay_->mutex);
            if (overlay_->aspect > 0.0f) layer.aspect = overlay_->aspect;
        }
        const float t = std::chrono::duration<float>(Clock::now() - overlay_shown_at_).count() / 0.15f;
        const float a = std::clamp(t, 0.0f, 1.0f);
        layer.alpha = a * (2.0f - a); // ease out
    }
    if (!live_->fps_counter.load(std::memory_order_relaxed)) fps_.reset();
    else if (!menu && shows_display(live_->screen_display->load(std::memory_order_relaxed)) && draw_fps(target_->extent(), layers[count])) ++count;
    if (run_note_ != nullptr && !menu && draw_note(target_->extent(), layers[count])) ++count;
    if (run_note_ != nullptr && !menu && draw_figures(target_->extent(), layers[count])) ++count;
    const auto submitted = Clock::now();
    target_->record(f.main, index, layers, count);
    submit(false, true, index);
    cost.swap_us += std::chrono::duration<double, std::micro>(Clock::now() - submitted).count();
    // Frame pacing (the Video tab's measurement): as the OpenGL renderer counts it, from the moment the picture went
    // to the window; "swap" is the submit and the present, which never wait for the display here.
    last_show_ = Clock::now();
    if (!failed_ && !redraw_only_ && live_->fps_counter.load(std::memory_order_relaxed)) fps_.shown(last_show_);
    if (run_note_ != nullptr && !failed_ && !redraw_only_) run_figures_.shown(last_show_);
    if (live_->frame_pacing.active() && !redraw_only_) {
        const auto shown = last_show_;
        if (!failed_) {
            pacing_totals_.swap_us += std::chrono::duration<double, std::micro>(shown - present_start_).count();
            pacing_totals_.show_us += std::chrono::duration<double, std::micro>(shown - show_start).count();
            pacing_totals_.game_cpu_us = live_->game_cpu_us ? static_cast<double>(live_->game_cpu_us()) : 0.0;
            pacing_totals_.drawing_cpu_us = static_cast<double>(host_thread_cpu_us());
            live_->frame_pacing.presented(shown, false, pacing_totals_);
        } else {
            ++pacing_totals_[PacingEvent::NonInterpolatedSwapFailed];
        }
    }
}

void VulkanBackend::finish_flip() {
    live_->quest_hud.store(hud_.finish_flip(frame_), std::memory_order_relaxed); // the horn's songs are shown over it
    ++frame_;
    flames_.clear();
    choose_fire();
    // The next flip's (the window or the setting may have changed).
    hud_.set_wide_aspect(live_->wide_aspect.load(std::memory_order_relaxed), live_->view_aspect.load(std::memory_order_relaxed));
    hud_.set_display(live_->screen_display->load(std::memory_order_relaxed));
    replay_.guard_band = guard_band();
    c_->save_pipeline_cache(false);
    spare_.give_back(tape_);
    spare_.end_flip();
    touched_.clear();
    cameras_.clear();
    camera_ = kNoCamera;
    if (draw_uses_.size() > 65536) draw_uses_.clear(); // addresses no longer drawn from are let go now and then
    retire_old_images();
    hd_text_->poll(frame_);
    seen_v_ = nullptr;
    pack_uploads_ = 0;
    trim_pack_memory();
    replacer_->log_counters(frame_, pack_replaced_, pack_images_.size(), pack_reused_, pack_bytes_);
    // Textures unused for 600 flips are dropped, every 256 flips.
    if ((frame_ & 255u) == 0) {
        for (auto i = textures_.begin(); i != textures_.end();) {
            if (frame_ - i->second.last_use > 600) {
                discard_image(i->second.image);
                i = textures_.erase(i);
            } else {
                ++i;
            }
        }
    }
}

// Whether there is memory for the targets at another internal resolution, beside those there are (they are kept for some
// flips more): as many images as will be made are, and let go of.
bool VulkanBackend::scale_fits(int scale) {
    std::vector<Image> images;
    const auto make = [&](std::uint32_t width, std::uint32_t height, bool depth) {
        Image image;
        const auto s = static_cast<std::uint32_t>(scale);
        const VkImageUsageFlags usage = (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        (!depth || depth_sampled_ ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u);
        if (!create_image(width * s, height * s, depth ? depth_format_ : kColorFormat, usage,
                          depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, image)) return false;
        images.push_back(image);
        return true;
    };
    bool fits = true;
    for (const auto &[address, rt] : targets_) fits = fits && make(rt.width, rt.height, false) && make(rt.width, rt.height, true);
    // The in-between pictures' target and the two pictures kept for them, and as much again for SMAA and the shadows.
    if (interpolate_) fits = fits && make(512u, 272u, true);
    for (int i = 0; i < (interpolate_ ? 6 : 3); ++i) fits = fits && make(512u, 272u, false);
    for (Image &image : images) destroy_image(image); // no command has used them
    return fits;
}

// The player changed the internal resolution.
void VulkanBackend::apply_live_scale() {
    const int wanted = std::min(live_->scale.exchange(0, std::memory_order_relaxed), 10);
    if (wanted <= 0 || wanted == scale_) return;
    if (wanted > scale_ && !scale_fits(wanted)) { // (a lower one is there to save memory)
        live_->scale_taken = scale_;
        std::fprintf(stderr, "[vulkan] no memory for internal resolution x%d: it stays x%d\n", wanted, scale_);
        return;
    }
    set_scale(wanted);
}

// The targets are made again at another internal resolution with the picture they hold, which a screen that draws only what
// changed still needs. Without memory for that beside the old ones they are drawn anew from the next picture on.
void VulkanBackend::set_scale(int scale) {
    scale_before_ = std::exchange(scale_, scale);
    decltype(targets_) made;
    bool fits = true;
    for (const auto &[address, rt] : targets_) {
        if (rt.framebuffer == VK_NULL_HANDLE) continue;
        Target t = rt;
        t.color = t.depth = {};
        t.framebuffer = t.color_only = t.glow_fb = VK_NULL_HANDLE;
        t.glow = {};
        t.glowing = 0;
        if (!(fits = allocate_target(t, rt.height))) break;
        made.emplace(address, t);
    }
    if (!fits) {
        for (auto &[address, t] : made) destroy_target(t);
        made.clear();
    }
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    for (auto &[address, t] : made) {
        const Image &old = targets_.at(address).color;
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        blit.dstSubresource = blit.srcSubresource;
        blit.srcOffsets[1] = {static_cast<std::int32_t>(old.width), static_cast<std::int32_t>(old.height), 1};
        blit.dstOffsets[1] = {static_cast<std::int32_t>(t.color.width), static_cast<std::int32_t>(t.color.height), 1};
        api_.vkCmdBlitImage(cmd, old.image, VK_IMAGE_LAYOUT_GENERAL, t.color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
    }
    if (!made.empty()) barrier(cmd);
    current_ = nullptr;
    setup_.target = nullptr;
    for (auto &[address, rt] : targets_) destroy_target(rt);
    targets_ = std::move(made);
    scale_frame_ = frame_;
    live_->scale_taken = scale;
    if (smaa_ready_) smaa_failed_ = false; // its images may fit now
    std::fprintf(stderr, "[vulkan] internal resolution x%d\n", scale_);
}


// ---------------------------------------------------------------- post-processing: SMAA and the menu's blur

VkShaderModule VulkanBackend::shader_module(const std::uint32_t *code, std::size_t bytes) {
    std::vector<std::uint32_t> other;
    if (lab_variant_ > 0) { // MHF_VK_LAB: this variant's shader in place of the one whose words hash to the file's name
        std::uint64_t hash = 14695981039346656037ull;
        for (std::size_t i = 0; i < bytes / 4; ++i) hash = (hash ^ code[i]) * 1099511628211ull;
        char name[64];
        std::snprintf(name, sizeof name, "/%d.%016llx.spv", lab_variant_, static_cast<unsigned long long>(hash));
        if (std::FILE *f = std::fopen((lab_folder_ + name).c_str(), "rb"); f != nullptr) {
            std::fseek(f, 0, SEEK_END);
            other.resize(static_cast<std::size_t>(std::max(0L, std::ftell(f))) / 4);
            std::fseek(f, 0, SEEK_SET);
            if (!other.empty() && std::fread(other.data(), 4, other.size(), f) == other.size()) code = other.data(), bytes = other.size() * 4;
            std::fclose(f);
        }
    }
    auto info = vk::make<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
    info.codeSize = bytes;
    info.pCode = code;
    VkShaderModule m{};
    if (!vk::check(api_.vkCreateShaderModule(dev_, &info, nullptr, &m), "vkCreateShaderModule")) return VK_NULL_HANDLE;
    post_modules_.push_back(m);
    return m;
}

// Debugging (MHF_VK_LAB=<folder>, MHF_VK_LAB_VARIANTS=<n>, with MHF_VK_GPU_STEPS=1): shaders compared in one run. `make` makes
// `members`; with the lab on once more for every variant, with the shaders of it that the folder holds. They take turns every two
// seconds, all players' renderers at the same moments, and the GPU's steps are told for each turn.
void VulkanBackend::lab_make(std::initializer_list<VkPipeline *> members, const std::function<void()> &make) {
    make();
    if (lab_variants_ == 0) return;
    const std::size_t first = lab_.size();
    for (VkPipeline *m : members) lab_.push_back({m, {*m}});
    for (lab_variant_ = 1; lab_variant_ <= lab_variants_; ++lab_variant_) {
        make();
        for (std::size_t i = first; i < lab_.size(); ++i) lab_[i].made.push_back(*lab_[i].member);
    }
    lab_variant_ = 0;
    for (std::size_t i = first; i < lab_.size(); ++i) *lab_[i].member = lab_[i].made[static_cast<std::size_t>(lab_turn_)];
}

void VulkanBackend::lab_turn() {
    if (lab_variants_ == 0) return;
    const auto slot = std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count() / 2;
    const int turn = static_cast<int>(slot % (lab_variants_ + 1));
    if (turn == lab_turn_) return;
    if (gpu_steps_.on) gpu_steps_.report(lab_turn_);
    if (gpu_steps_.on) {
        std::fprintf(stderr, "[lab] triangles that discard nothing %llu, others %llu; %zu pipelines\n", static_cast<unsigned long long>(drawn_keeping_),
                     static_cast<unsigned long long>(drawn_discarding_), pipelines_.size());
        drawn_keeping_ = drawn_discarding_ = 0;
    }
    lab_turn_ = turn;
    static const bool lab_draw = std::getenv("MHF_VK_LAB_DRAW") != nullptr; // variant 1: draw.frag looks all of its state up; 2: made for whether it discards
    if (lab_draw) draw_level_ = turn == 1 ? 0 : turn == 2 ? 1 : 2;
    for (const LabPipeline &p : lab_) *p.member = p.made[static_cast<std::size_t>(turn)];
}

// The render pass and the pipeline layout both effects draw with.
bool VulkanBackend::ensure_post() {
    if (post_pass_ != VK_NULL_HANDLE && post_layout_ != VK_NULL_HANDLE) return true;
    if (post_pass_ == VK_NULL_HANDLE) {
        // One colour image, cleared (SMAA's passes discard where there is nothing to write), kept in GENERAL as every image here.
        VkAttachmentDescription attachment{};
        attachment.format = kColorFormat;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        attachment.initialLayout = attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_GENERAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_ref;
        auto pass = vk::make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        pass.attachmentCount = 1;
        pass.pAttachments = &attachment;
        pass.subpassCount = 1;
        pass.pSubpasses = &subpass;
        if (!vk::check(api_.vkCreateRenderPass(dev_, &pass, nullptr, &post_pass_), "vkCreateRenderPass (post)")) return false;
    }
    const VkDescriptorSetLayout sets[3] = {set_layout_, set_layout_, set_layout_};
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PostConstants)};
    auto info = vk::make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    info.setLayoutCount = 3;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &range;
    return vk::check(api_.vkCreatePipelineLayout(dev_, &info, nullptr, &post_layout_), "vkCreatePipelineLayout (post)");
}

// A rectangle over the viewport (four vertices, no vertex buffer), nothing blended or tested. `pass` is post_pass_ or
// target_pass_ (SMAA's last pass draws into the render target itself).
VkPipeline VulkanBackend::make_compute_pipeline(VkShaderModule shader, VkPipelineLayout layout) {
    if (shader == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    auto info = vk::make<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr};
    info.layout = layout;
    VkPipeline p{};
    if (!vk::check(api_.vkCreateComputePipelines(dev_, c_->pipeline_cache, 1, &info, nullptr, &p), "vkCreateComputePipelines")) return VK_NULL_HANDLE;
    c_->pipeline_cache_changed();
    return p;
}

VkPipeline VulkanBackend::make_post_pipeline(VkShaderModule vs, VkShaderModule fs, VkRenderPass pass) {
    if (vs == VK_NULL_HANDLE || fs == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
    auto input = vk::make<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    auto assembly = vk::make<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    auto viewport = vk::make<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    auto raster = vk::make<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    auto multisample = vk::make<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    auto depth = vk::make<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    depth.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    auto blending = vk::make<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blending.attachmentCount = 1;
    blending.pAttachments = &blend;
    const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    auto dynamic = vk::make<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    auto info = vk::make<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamic;
    info.layout = post_layout_;
    info.renderPass = pass;
    VkPipeline p{};
    if (!vk::check(api_.vkCreateGraphicsPipelines(dev_, c_->pipeline_cache, 1, &info, nullptr, &p), "vkCreateGraphicsPipelines (post)")) {
        return VK_NULL_HANDLE;
    }
    c_->pipeline_cache_changed();
    return p;
}

bool VulkanBackend::make_post_framebuffer(const Image &image, VkFramebuffer &out) {
    auto fb = vk::make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
    fb.renderPass = post_pass_;
    fb.attachmentCount = 1;
    fb.pAttachments = &image.view;
    fb.width = image.width;
    fb.height = image.height;
    fb.layers = 1;
    return vk::check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &out), "vkCreateFramebuffer (post)");
}

// Destroyed once the GPU is done with this frame.
void VulkanBackend::drop_framebuffer(VkFramebuffer &fb) {
    if (fb == VK_NULL_HANDLE) return;
    const VkFramebuffer gone = fb;
    fb = VK_NULL_HANDLE;
    frames_[static_cast<std::size_t>(current_frame_)].garbage.push_back([this, gone] { api_.vkDestroyFramebuffer(dev_, gone, nullptr); });
}

// One pass of an effect: `area` of `framebuffer` drawn over with `pipeline`, reading `sets`. Begins and ends its own
// render pass (none may be open), and leaves what it drew ready to be read.
void VulkanBackend::post_draw(VkRenderPass pass, VkFramebuffer framebuffer, VkExtent2D area, VkPipeline pipeline,
                              const VkDescriptorSet *sets, std::uint32_t count, const PostConstants &constants) {
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    const VkClearValue clear{};
    auto info = vk::make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    info.renderPass = pass;
    info.framebuffer = framebuffer;
    info.renderArea = {{0, 0}, area};
    info.clearValueCount = pass == post_pass_ ? 1u : 0u; // target_pass_ loads what is there
    info.pClearValues = &clear;
    api_.vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(area.width), static_cast<float>(area.height), 0.0f, 1.0f};
    api_.vkCmdSetViewport(cmd, 0, 1, &viewport);
    const VkRect2D scissor{{0, 0}, area};
    api_.vkCmdSetScissor(cmd, 0, 1, &scissor);
    api_.vkCmdPushConstants(cmd, post_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof constants, &constants);
    api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout_, 0, count, sets, 0, nullptr);
    api_.vkCmdDraw(cmd, 4, 1, 0, 0);
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
}

void VulkanBackend::drop_smaa_targets() {
    if (smaa_pool_ != VK_NULL_HANDLE) {
        frames_[static_cast<std::size_t>(current_frame_)].garbage.push_back([this, pool = smaa_pool_, list = smaa_list_]() mutable {
            api_.vkDestroyDescriptorPool(dev_, pool, nullptr);
            destroy_buffer(list);
        });
        smaa_pool_ = VK_NULL_HANDLE;
        smaa_list_ = {};
    }
    discard_image(smaa_color_);
    discard_image(smaa_edges_);
    discard_image(smaa_weights_);
}

// What the SMAA dispatches' bindings are: 0 the picture, 1 the edges written, 2 the list, 3 the edges read, 4 and 5 the look-up
// textures, 6 the weights written.
constexpr std::uint32_t kSmaaBindings = 7;
constexpr VkDescriptorType smaa_binding(std::uint32_t i) {
    if (i == 2) return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    return i == 1 || i == 6 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

// SMAA is off for good.
bool VulkanBackend::smaa_fail(const char *what) {
    std::fprintf(stderr, "[vulkan] SMAA: %s; SMAA off\n", what);
    drop_smaa_targets();
    smaa_failed_ = memory_short_ = true;
    return false;
}

// SMAA's pipelines and look-up textures, once: with the renderer where SMAA is on (init), else with its first picture.
// False, and SMAA off (logged), when something cannot be made.
bool VulkanBackend::smaa_setup() {
    if (smaa_failed_) return false;
    const auto fail = [this](const char *what) { return smaa_fail(what); };
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    if (!smaa_ready_) {
        if (!ensure_post()) return fail("no render pass");
        VkDescriptorSetLayoutBinding bindings[kSmaaBindings]{};
        for (std::uint32_t i = 0; i < kSmaaBindings; ++i) bindings[i] = {i, smaa_binding(i), 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        auto set = vk::make<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        set.bindingCount = kSmaaBindings;
        set.pBindings = bindings;
        const VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(float)};
        auto layout = vk::make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        layout.setLayoutCount = 1;
        layout.pSetLayouts = &smaa_set_layout_;
        layout.pushConstantRangeCount = 1;
        layout.pPushConstantRanges = &range;
        if ((smaa_set_layout_ == VK_NULL_HANDLE &&
             !vk::check(api_.vkCreateDescriptorSetLayout(dev_, &set, nullptr, &smaa_set_layout_), "vkCreateDescriptorSetLayout (SMAA)")) ||
            (smaa_layout_ == VK_NULL_HANDLE && !vk::check(api_.vkCreatePipelineLayout(dev_, &layout, nullptr, &smaa_layout_), "vkCreatePipelineLayout (SMAA)"))) {
            return fail("no layout");
        }
        lab_make({&smaa_edge_, &smaa_weight_, &smaa_blend_}, [&] {
            smaa_edge_ = make_compute_pipeline(shader_module(vk::kSmaaEdgeCompSpirv, sizeof vk::kSmaaEdgeCompSpirv), smaa_layout_);
            smaa_weight_ = make_compute_pipeline(shader_module(vk::kSmaaWeightCompSpirv, sizeof vk::kSmaaWeightCompSpirv), smaa_layout_);
            smaa_blend_ = make_post_pipeline(shader_module(vk::kPresentVertSpirv, sizeof vk::kPresentVertSpirv),
                                             shader_module(vk::kSmaaBlendFragSpirv, sizeof vk::kSmaaBlendFragSpirv), target_pass_);
        });
        if (smaa_edge_ == VK_NULL_HANDLE || smaa_weight_ == VK_NULL_HANDLE || smaa_blend_ == VK_NULL_HANDLE) return fail("no pipelines");
        // The look-up textures (third_party/smaa), row 0 at the top as they are stored.
        const auto upload = [&](const smaa::LutView &lut, VkFormat format, Image &out) {
            const VkDeviceSize bytes = lut.size;
            const Slice staging = allocate(bytes, 16);
            if (staging.data == nullptr ||
                !create_image(static_cast<std::uint32_t>(lut.width), static_cast<std::uint32_t>(lut.height), format,
                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, out)) {
                return false;
            }
            std::memcpy(staging.data, lut.data, lut.size);
            initialize_layout(cmd, out.image, VK_IMAGE_ASPECT_COLOR_BIT);
            VkBufferImageCopy copy{};
            copy.bufferOffset = staging.offset;
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {out.width, out.height, 1};
            api_.vkCmdCopyBufferToImage(cmd, staging.buffer, out.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
            return true;
        };
        if (!upload(smaa::area_tex(), VK_FORMAT_R8G8_UNORM, smaa_area_) || !upload(smaa::search_tex(), VK_FORMAT_R8_UNORM, smaa_search_)) {
            return fail("no look-up textures");
        }
        barrier(cmd);
        smaa_ready_ = true;
    }
    return true;
}

// And its images at `w` x `h`.
bool VulkanBackend::ensure_smaa(std::uint32_t w, std::uint32_t h) {
    if (!smaa_setup()) return false;
    const auto fail = [this](const char *what) { return smaa_fail(what); };
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    if (smaa_edges_.image != VK_NULL_HANDLE && smaa_edges_.width == w && smaa_edges_.height == h) return true;
    drop_smaa_targets();
    const VkImageUsageFlags stored = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    const VkDeviceSize list_bytes = 16u + VkDeviceSize{w} * h; // room for a quarter of the pixels; more keep their edges
    const VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    auto pool = vk::make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.maxSets = 1;
    pool.poolSizeCount = 3;
    pool.pPoolSizes = sizes;
    if (!create_image(w, h, kColorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, smaa_color_) ||
        !create_image(w, h, kColorFormat, stored, VK_IMAGE_ASPECT_COLOR_BIT, smaa_edges_) ||
        !create_image(w, h, kColorFormat, stored, VK_IMAGE_ASPECT_COLOR_BIT, smaa_weights_) ||
        !vk::check(api_.vkCreateDescriptorPool(dev_, &pool, nullptr, &smaa_pool_), "vkCreateDescriptorPool (SMAA)") ||
        !create_buffer(list_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, smaa_list_)) {
        return fail("no images");
    }
    auto set = vk::make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
    set.descriptorPool = smaa_pool_;
    set.descriptorSetCount = 1;
    set.pSetLayouts = &smaa_set_layout_;
    if (!vk::check(api_.vkAllocateDescriptorSets(dev_, &set, &smaa_set_), "vkAllocateDescriptorSets (SMAA)")) return fail("no descriptors");
    const VkImageView views[kSmaaBindings] = {smaa_color_.view, smaa_edges_.view, VK_NULL_HANDLE, smaa_edges_.view, smaa_area_.view, smaa_search_.view, smaa_weights_.view};
    const VkDescriptorBufferInfo list{smaa_list_.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo images[kSmaaBindings]{};
    VkWriteDescriptorSet writes[kSmaaBindings]{};
    for (std::uint32_t i = 0; i < kSmaaBindings; ++i) {
        images[i] = {smaa_binding(i) == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? samplers_[1 | 2 | 4] : VK_NULL_HANDLE, views[i], VK_IMAGE_LAYOUT_GENERAL};
        writes[i] = vk::make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        writes[i].dstSet = smaa_set_;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = smaa_binding(i);
        writes[i].pImageInfo = &images[i];
        writes[i].pBufferInfo = &list;
    }
    api_.vkUpdateDescriptorSets(dev_, kSmaaBindings, writes, 0, nullptr);
    for (const Image *i : {&smaa_color_, &smaa_edges_, &smaa_weights_}) initialize_layout(cmd, i->image, VK_IMAGE_ASPECT_COLOR_BIT);
    return true;
}

// SMAA 1x on what is drawn in `rt` so far (the 3D of the picture), in the visible 480x272 at the internal resolution: the pixels
// of its edges are gathered in a list, their weights worked out for those alone, and the pixels beside them drawn over the picture.
void VulkanBackend::apply_smaa(Target &rt) {
    if (failed_ || smaa_failed_ || rt.framebuffer == VK_NULL_HANDLE) return;
    const std::uint32_t s = static_cast<std::uint32_t>(scale_);
    const std::uint32_t w = std::min(480u, rt.width) * s, h = std::min(272u, rt.height) * s;
    if (w == 0 || h == 0 || w > rt.color.width || h > rt.color.height) return;
    end_pass();
    if (!ensure_smaa(w, h)) return;
    gpu_step(kGpuDrawing);
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    barrier(cmd); // what used the list and the images last is done
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = copy.srcSubresource;
    copy.extent = {w, h, 1};
    api_.vkCmdCopyImage(cmd, rt.color.image, VK_IMAGE_LAYOUT_GENERAL, smaa_color_.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    const std::uint32_t none[4] = {0, 1, 1, 0}; // smaa_list.glsl: no group yet (of one by one), no pixel
    api_.vkCmdUpdateBuffer(cmd, smaa_list_.buffer, 0, sizeof none, none);
    barrier(cmd);
    gpu_step(kGpuSmaaCopy);
    const PostConstants metrics{{1.0f / static_cast<float>(w), 1.0f / static_cast<float>(h), static_cast<float>(w), static_cast<float>(h), 0.0f, 0.0f, 0.0f, 0.0f}};
    api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, smaa_layout_, 0, 1, &smaa_set_, 0, nullptr);
    api_.vkCmdPushConstants(cmd, smaa_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(float), &metrics);
    api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, smaa_edge_);
    api_.vkCmdDispatch(cmd, (w + 7u) / 8u, (h + 7u) / 8u, 1);
    barrier(cmd);
    gpu_step(kGpuSmaaEdges);
    api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, smaa_weight_);
    api_.vkCmdDispatchIndirect(cmd, smaa_list_.buffer, 0);
    barrier(cmd);
    gpu_step(kGpuSmaaWeights);
    const VkSampler linear = samplers_[1 | 2 | 4];
    const VkDescriptorSet sets[3] = {descriptor_for(smaa_color_.view, linear), descriptor_for(smaa_weights_.view, linear), descriptor_for(smaa_edges_.view, linear)};
    if (sets[0] == VK_NULL_HANDLE || sets[1] == VK_NULL_HANDLE || sets[2] == VK_NULL_HANDLE) return;
    post_draw(target_pass_, rt.framebuffer, {w, h}, smaa_blend_, sets, 3, metrics); // its depth is left as it is
    gpu_step(kGpuSmaa);
}

// ---------------------------------------------------------------- projected shadows

// What the shadows' rules read of a batch (shadow::Batch).
shadow::Batch VulkanBackend::shadow_batch(const Setup &setup) const {
    const auto R = [&](std::uint32_t reg) { return key_reg(setup.key, reg); };
    shadow::Batch b;
    b.through = setup.through;
    b.clear = (R(kClearMode) & 1u) != 0;
    b.textured = setup.textured;
    b.skinned = ((R(kVertexType) >> 9u) & 3u) != 0;
    b.blended = (R(kAlphaBlendEnable) & 1u) != 0;
    b.depth_test = (R(kZTestEnable) & 1u) != 0;
    b.depth_write = (R(kZWriteDisable) & 1u) == 0;
    b.blend_mode = R(kBlendMode);
    b.blend_fixed_b = R(kBlendFixedB);
    b.tex_hash = setup.tex_hash;
    b.layer = setup.layer;
    b.target = setup.target_address;
    b.moving = setup.moving;
    b.haze = setup.haze;
    b.listed = setup.listed;
    b.largest_draw = setup.largest_draw;
    return b;
}

// The maps at the planner's size, or at the biggest below it there is memory for (four players have twelve of them).
bool VulkanBackend::make_shadow_maps() {
    const gpu::LateFlips::Scope timed(gpu::LateFlips::kShadowMaps);
    static const int none_from = std::getenv("MHF_SHADOW_NO_MEMORY") != nullptr ? std::atoi(std::getenv("MHF_SHADOW_NO_MEMORY")) : 1 << 30; // tests: none for this size and over
    for (;;) {
        const auto size = static_cast<std::uint32_t>(shadow_->map_size());
        bool made = shadow_->map_size() < none_from;
        for (ShadowMap &m : shadow_maps_) {
            drop_shadow_map(m);
            made = made && make_shadow_map(size, m);
        }
        // The kept scenery's is made later, when first needed: room for it now, or it fails then.
        if (made && shadow_seen_.framebuffer != VK_NULL_HANDLE) drop_shadow_map(shadow_seen_);
        if (made) made = make_shadow_map(size, shadow_seen_);
        if (made) return true;
        std::fprintf(stderr, "[vulkan] projected shadows: no memory for maps of %u\n", size);
        for (ShadowMap &m : shadow_maps_) drop_shadow_map(m);
        drop_shadow_map(shadow_seen_);
        if (!shadow_->lower_quality()) return false;
    }
}

// A map: the kind (R8) and the depth seen from the sun, cleared.
bool VulkanBackend::make_shadow_map(std::uint32_t size, ShadowMap &out) {
    const VkImageUsageFlags copies = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!create_image(size, size, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | copies, VK_IMAGE_ASPECT_COLOR_BIT, out.kind)) {
        return false;
    }
    if (!create_image(size, size, shadow_depth_format_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | copies, VK_IMAGE_ASPECT_DEPTH_BIT,
                      out.depth)) {
        destroy_image(out.kind);
        return false;
    }
    const VkImageView views[2] = {out.kind.view, out.depth.view};
    auto fb = vk::make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
    fb.renderPass = shadow_map_pass_;
    fb.attachmentCount = 2;
    fb.pAttachments = views;
    fb.width = fb.height = size;
    fb.layers = 1;
    if (!vk::check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &out.framebuffer), "vkCreateFramebuffer (shadow map)")) {
        destroy_image(out.kind);
        destroy_image(out.depth);
        return false;
    }
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    initialize_layout(cmd, out.kind.image, VK_IMAGE_ASPECT_COLOR_BIT);
    initialize_layout(cmd, out.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT);
    const VkClearColorValue none{};
    const VkClearDepthStencilValue far{1.0f, 0};
    const VkImageSubresourceRange color_range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkImageSubresourceRange depth_range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    api_.vkCmdClearColorImage(cmd, out.kind.image, VK_IMAGE_LAYOUT_GENERAL, &none, 1, &color_range);
    api_.vkCmdClearDepthStencilImage(cmd, out.depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &depth_range);
    barrier(cmd);
    return true;
}

void VulkanBackend::drop_shadow_map(ShadowMap &map) {
    map.scenery = 0;
    drop_framebuffer(map.framebuffer);
    discard_image(map.kind);
    discard_image(map.depth);
}

// A pipeline of the shadows' own: `vertices` 0 none (a rectangle over the viewport, a triangle strip of four), 1 a map's
// pieces (eye x, y, z and u, v; tested and written into the depth), 2 the facing triangles (eye x, y, z, reach, depth
// correction); `blend` 0 none, 1 the darker of the two (facing), 2 none and no alpha (clearing), 3 multiplied into what
// is there, alpha kept (applying).
VkPipeline VulkanBackend::make_shadow_pipeline(VkShaderModule vs, VkShaderModule fs, VkRenderPass pass, int vertices, int blend_kind) {
    if (vs == VK_NULL_HANDLE || fs == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr};
    const VkVertexInputBindingDescription binding{0, 5 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription map_attributes[2] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32G32_SFLOAT, 3 * sizeof(float)},
    };
    const VkVertexInputAttributeDescription facing_attributes[3] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
        {1, 0, VK_FORMAT_R32_SFLOAT, 3 * sizeof(float)},
        {2, 0, VK_FORMAT_R32_SFLOAT, 4 * sizeof(float)},
    };
    auto input = vk::make<VkPipelineVertexInputStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO);
    if (vertices != 0) {
        input.vertexBindingDescriptionCount = 1;
        input.pVertexBindingDescriptions = &binding;
        input.vertexAttributeDescriptionCount = vertices == 1 ? 2u : 3u;
        input.pVertexAttributeDescriptions = vertices == 1 ? map_attributes : facing_attributes;
    }
    auto assembly = vk::make<VkPipelineInputAssemblyStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO);
    assembly.topology = vertices == 0 ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    auto viewport = vk::make<VkPipelineViewportStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO);
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    auto raster = vk::make<VkPipelineRasterizationStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO);
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    auto multisample = vk::make<VkPipelineMultisampleStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO);
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    auto depth = vk::make<VkPipelineDepthStencilStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO);
    depth.depthTestEnable = vertices == 1 ? VK_TRUE : VK_FALSE;
    depth.depthWriteEnable = vertices == 1 ? VK_TRUE : VK_FALSE;
    depth.depthCompareOp = vertices == 1 ? VK_COMPARE_OP_LESS : VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (blend_kind == 1) {
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_A_BIT; // the factor's g and b hold the distance
        blend.srcAlphaBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_MIN;
    } else if (blend_kind == 2) {
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
    } else if (blend_kind == 3) {
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    } else if (blend_kind == 4) { // over what is there by the blend constants' share (both maps' factors mixed)
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA;
        blend.dstColorBlendFactor = blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
        blend.colorBlendOp = blend.alphaBlendOp = VK_BLEND_OP_ADD;
    } else if (blend_kind == 5) { // the darker of the two, its alpha kept (the player's own shadow over mixed ones)
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.colorBlendOp = VK_BLEND_OP_MIN;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
    }
    auto blending = vk::make<VkPipelineColorBlendStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO);
    blending.attachmentCount = 1;
    blending.pAttachments = &blend;
    const VkDynamicState dynamic_states[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS};
    auto dynamic = vk::make<VkPipelineDynamicStateCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO);
    dynamic.dynamicStateCount = blend_kind == 4 ? 3u : 2u;
    dynamic.pDynamicStates = dynamic_states;
    auto info = vk::make<VkGraphicsPipelineCreateInfo>(VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO);
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pDepthStencilState = &depth;
    info.pColorBlendState = &blending;
    info.pDynamicState = &dynamic;
    info.layout = shadow_layout_;
    info.renderPass = pass;
    VkPipeline p{};
    if (!vk::check(api_.vkCreateGraphicsPipelines(dev_, c_->pipeline_cache, 1, &info, nullptr, &p), "vkCreateGraphicsPipelines (shadow)")) {
        return VK_NULL_HANDLE;
    }
    c_->pipeline_cache_changed();
    return p;
}

// The draw pipeline of a batch drawn again into the shadows' mask: its depth test, no depth written, blended as the mask
// gathers (make_pipeline's `mask`).
VkPipeline VulkanBackend::mask_pipeline(const PipelineKey &key, bool lifted) {
    PipelineKey k{};
    // The in-between pictures take their flip's mask, where what moves stands elsewhere already: with what it hides left out, its
    // outline at the flip stayed as a hole, a dark copy of a weapon or a stone in the dust beside it. So then all of an effect goes
    // in: shadow_soft.frag leaves alone what lies nearer than the mask's nearest depth.
    k.depth_test = interpolate_ ? 0 : key.depth_test;
    k.depth_compare = key.depth_compare;
    const std::uint32_t id = std::uint32_t{k.depth_test} | std::uint32_t{k.depth_compare} << 8u | (lifted ? 1u << 16u : 0u) | (interpolate_ ? 1u << 17u : 0u);
    if (const auto found = shadow_mask_pipelines_.find(id); found != shadow_mask_pipelines_.end()) return found->second;
    const VkPipeline p = make_pipeline(k, lifted ? 2 : 1);
    if (p != VK_NULL_HANDLE) {
        shadow_mask_pipelines_.emplace(id, p);
        c_->pipeline_cache_changed();
    }
    return p;
}

// Everything the shadows draw with, made the first time they run. False (logged once), and no shadows, when something
// cannot be made: the Video tab's switch then does nothing with this renderer.
bool VulkanBackend::shadow_setup() {
    if (shadow_tried_) return shadow_ready_;
    shadow_tried_ = true;
    const gpu::LateFlips::Scope timed(gpu::LateFlips::kShadowSetup);
    if (!shadow_pipelines()) return false;
    // The maps at the chosen quality (0 low 2048, 1 medium 4096, 2 high 8192); run_shadow makes them again on a change.
    shadow_->set_quality(live_->shadow_quality.load(std::memory_order_relaxed));
    const bool maps = make_shadow_maps();
    const auto size = static_cast<std::uint32_t>(shadow_->map_size());
    if (!maps || !make_shadow_map(shadow::kAtlasSize, shadow_small_)) {
        std::fprintf(stderr, "[vulkan] projected shadows: no maps; shadows off\n");
        return false;
    }
    shadow_ready_ = true;
    std::fprintf(stderr, "[vulkan] projected shadows: maps %u, %s, mask %s\n", size,
                 shadow_depth_format_ == VK_FORMAT_D32_SFLOAT ? "D32_SFLOAT" : "D16_UNORM",
                 shadow_mask_format_ == VK_FORMAT_R32G32B32A32_SFLOAT ? "RGBA32F" : "RGBA16F");
    return true;
}

// All but the maps, once: with the renderer where shadows are on (init), else when they first are.
bool VulkanBackend::shadow_pipelines() {
    if (shadow_made_) return shadow_made_ok_;
    shadow_made_ = true;
    if (started_) std::fprintf(stderr, "[vulkan] projected shadows: their pipelines are made during play (they were off at the start)\n");
    const auto fail = [&](const char *what) {
        std::fprintf(stderr, "[vulkan] projected shadows: %s; shadows off\n", what);
        return false;
    };
    if (!depth_sampled_) return fail("the render targets' depth format cannot be read by a shader");
    const VkFormatFeatureFlags map_depth = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    shadow_depth_format_ = c_->format_supports(VK_FORMAT_D32_SFLOAT, map_depth) ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_D16_UNORM;
    const VkFormatFeatureFlags mask = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                      VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    shadow_mask_format_ = c_->format_supports(VK_FORMAT_R32G32B32A32_SFLOAT, mask) ? VK_FORMAT_R32G32B32A32_SFLOAT
                                                                                    : VK_FORMAT_R16G16B16A16_SFLOAT;
    // Render passes: every image stays in GENERAL, loaded and stored (a map is cleared inside its pass when drawn anew).
    const auto make_pass = [&](VkFormat color, VkFormat depth, VkRenderPass &out, bool cleared = false) {
        VkAttachmentDescription attachments[2]{};
        for (VkAttachmentDescription &a : attachments) {
            a.samples = VK_SAMPLE_COUNT_1_BIT;
            a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            a.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            a.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            a.initialLayout = a.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        if (cleared) attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        attachments[0].format = color;
        attachments[1].format = depth;
        const VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_GENERAL}, depth_ref{1, VK_IMAGE_LAYOUT_GENERAL};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_ref;
        subpass.pDepthStencilAttachment = depth != VK_FORMAT_UNDEFINED ? &depth_ref : nullptr;
        auto pass = vk::make<VkRenderPassCreateInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
        pass.attachmentCount = depth != VK_FORMAT_UNDEFINED ? 2u : 1u;
        pass.pAttachments = attachments;
        pass.subpassCount = 1;
        pass.pSubpasses = &subpass;
        return vk::check(api_.vkCreateRenderPass(dev_, &pass, nullptr, &out), "vkCreateRenderPass (shadow)");
    };
    if (!make_pass(VK_FORMAT_R8_UNORM, shadow_depth_format_, shadow_map_pass_) ||
        !make_color_pass() ||
        !make_pass(VK_FORMAT_R32_SFLOAT, VK_FORMAT_UNDEFINED, ao_depth_pass_) ||
        !make_pass(shadow_mask_format_, depth_format_, shadow_mask_pass_) || !make_pass(shadow_mask_format_, depth_format_, shadow_mask_first_, true) ||
        !make_pass(shadow_mask_format_, VK_FORMAT_UNDEFINED, shadow_mask_small_) || !make_pass(shadow_mask_format_, VK_FORMAT_UNDEFINED, shadow_mask_small_first_, true)) {
        return fail("no render passes");
    }
    // The uniform block, one per draw (a dynamic offset into the frame's buffer), then four images.
    const VkDescriptorSetLayoutBinding uniform{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1,
                                               VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    auto set = vk::make<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set.bindingCount = 1;
    set.pBindings = &uniform;
    if (!vk::check(api_.vkCreateDescriptorSetLayout(dev_, &set, nullptr, &shadow_uniform_layout_), "vkCreateDescriptorSetLayout (shadow)")) {
        return fail("no descriptor set layout");
    }
    const VkDescriptorSetLayout sets[5] = {shadow_uniform_layout_, set_layout_, set_layout_, set_layout_, set_layout_};
    const VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ShadowPieceConstants)};
    auto layout = vk::make<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
    layout.setLayoutCount = 5;
    layout.pSetLayouts = sets;
    layout.pushConstantRangeCount = 1;
    layout.pPushConstantRanges = &range;
    if (!vk::check(api_.vkCreatePipelineLayout(dev_, &layout, nullptr, &shadow_layout_), "vkCreatePipelineLayout (shadow)")) {
        return fail("no pipeline layout");
    }
    const VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kFrames};
    auto pool = vk::make<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
    pool.maxSets = kFrames;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &pool_size;
    if (!vk::check(api_.vkCreateDescriptorPool(dev_, &pool, nullptr, &shadow_uniform_pool_), "vkCreateDescriptorPool (shadow)")) {
        return fail("no descriptor pool");
    }
    shadow_uniform_align_ = std::max<VkDeviceSize>(16, c_->properties.limits.minUniformBufferOffsetAlignment);
    for (ShadowUniformBuffer &u : shadow_uniforms_) {
        if (!create_buffer(kShadowUniformBytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, u.buffer) || u.buffer.mapped == nullptr) {
            return fail("no uniform buffers");
        }
        auto alloc = vk::make<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        alloc.descriptorPool = shadow_uniform_pool_;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &shadow_uniform_layout_;
        if (!vk::check(api_.vkAllocateDescriptorSets(dev_, &alloc, &u.set), "vkAllocateDescriptorSets (shadow)")) return fail("no descriptor sets");
        const VkDescriptorBufferInfo buffer{u.buffer.buffer, 0, sizeof(ShadowUniforms)};
        auto write = vk::make<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        write.dstSet = u.set;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        write.pBufferInfo = &buffer;
        api_.vkUpdateDescriptorSets(dev_, 1, &write, 0, nullptr);
    }
    const auto module = [&](const std::uint32_t *code, std::size_t bytes) { return shader_module(code, bytes); };
    lab_make({&shadow_map_pipeline_, &shadow_factor_pipeline_, &shadow_factor_mix_pipeline_, &shadow_factor_min_pipeline_, &shadow_facing_pipeline_,
              &shadow_clear_pipeline_, &shadow_soft_pipeline_, &shadow_apply_pipeline_}, [&] {
        const VkShaderModule quad = module(vk::kShadowQuadVertSpirv, sizeof vk::kShadowQuadVertSpirv);
        const VkShaderModule facing_vs = module(vk::kShadowFacingVertSpirv, sizeof vk::kShadowFacingVertSpirv);
        const VkShaderModule facing_fs = module(vk::kShadowFacingFragSpirv, sizeof vk::kShadowFacingFragSpirv);
        shadow_map_pipeline_ = make_shadow_pipeline(module(vk::kShadowMapVertSpirv, sizeof vk::kShadowMapVertSpirv),
                                                    module(vk::kShadowMapFragSpirv, sizeof vk::kShadowMapFragSpirv), shadow_map_pass_, 1, 0);
        shadow_factor_pipeline_ = make_shadow_pipeline(quad, module(vk::kShadowFactorFragSpirv, sizeof vk::kShadowFactorFragSpirv),
                                                       shadow_color_pass_, 0, 0);
        const VkShaderModule factor_fs = module(vk::kShadowFactorFragSpirv, sizeof vk::kShadowFactorFragSpirv);
        shadow_factor_mix_pipeline_ = make_shadow_pipeline(quad, factor_fs, shadow_color_pass_, 0, 4);
        shadow_factor_min_pipeline_ = make_shadow_pipeline(quad, factor_fs, shadow_color_pass_, 0, 5);
        shadow_facing_pipeline_ = make_shadow_pipeline(facing_vs, facing_fs, shadow_color_pass_, 2, 1);
        shadow_clear_pipeline_ = make_shadow_pipeline(facing_vs, facing_fs, shadow_color_pass_, 2, 2);
        shadow_soft_pipeline_ = make_shadow_pipeline(quad, module(vk::kShadowSoftFragSpirv, sizeof vk::kShadowSoftFragSpirv), shadow_color_pass_, 0, 0);
        shadow_apply_pipeline_ = make_shadow_pipeline(quad, module(vk::kShadowApplyFragSpirv, sizeof vk::kShadowApplyFragSpirv),
                                                      shadow_color_pass_, 0, 3);
    });
    for (const VkPipeline p : {shadow_map_pipeline_, shadow_factor_pipeline_, shadow_facing_pipeline_, shadow_clear_pipeline_, shadow_soft_pipeline_, shadow_apply_pipeline_,
                               shadow_factor_mix_pipeline_, shadow_factor_min_pipeline_}) {
        if (p == VK_NULL_HANDLE) return fail("no pipelines");
    }
    if (ao_strength_ > 0.0f) {
        lab_make({&ao_depth_pipeline_, &ao_pipeline_, &ao_blur_pipeline_}, [&] {
            const VkShaderModule quad = module(vk::kShadowQuadVertSpirv, sizeof vk::kShadowQuadVertSpirv);
            ao_depth_pipeline_ = make_shadow_pipeline(quad, module(vk::kAoDepthFragSpirv, sizeof vk::kAoDepthFragSpirv), ao_depth_pass_, 0, 0);
            ao_pipeline_ = ao_depth_pipeline_ == VK_NULL_HANDLE ? VK_NULL_HANDLE : make_shadow_pipeline(quad, module(vk::kAoFragSpirv, sizeof vk::kAoFragSpirv), shadow_color_pass_, 0, 0);
            ao_blur_pipeline_ = make_shadow_pipeline(quad, module(vk::kAoBlurFragSpirv, sizeof vk::kAoBlurFragSpirv), shadow_color_pass_, 0, 0);
        });
        live_->ambient_occlusion_available = ao_pipeline_ != VK_NULL_HANDLE && ao_blur_pipeline_ != VK_NULL_HANDLE;
        std::fprintf(stderr, "[vulkan] ambient occlusion: strength %.2f, radius %.0f%s\n", ao_strength_, ao_radius_,
                     ao_pipeline_ != VK_NULL_HANDLE && ao_blur_pipeline_ != VK_NULL_HANDLE ? "" : " (no pipelines: off)");
    }
    return shadow_made_ok_ = true;
}

// `u` into this frame's uniform buffer: the set to bind and its dynamic offset. False when the frame has no room left.
bool VulkanBackend::shadow_uniforms(const ShadowUniforms &u, VkDescriptorSet &set, std::uint32_t &offset) {
    ShadowUniformBuffer &b = shadow_uniforms_[static_cast<std::size_t>(current_frame_)];
    const VkDeviceSize at = (b.used + shadow_uniform_align_ - 1) / shadow_uniform_align_ * shadow_uniform_align_;
    if (b.buffer.mapped == nullptr || at + sizeof u > b.buffer.size) return false;
    std::memcpy(b.buffer.mapped + at, &u, sizeof u);
    b.used = at + sizeof u;
    set = b.set;
    offset = static_cast<std::uint32_t>(at);
    return true;
}

// The target's colour alone, to draw into while its depth is read.
VkFramebuffer VulkanBackend::color_framebuffer(Target &rt) {
    if (rt.color_only != VK_NULL_HANDLE) return rt.color_only;
    auto fb = vk::make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
    fb.renderPass = shadow_color_pass_;
    fb.attachmentCount = 1;
    fb.pAttachments = &rt.color.view;
    fb.width = rt.color.width;
    fb.height = rt.color.height;
    fb.layers = 1;
    if (!vk::check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &rt.color_only), "vkCreateFramebuffer (shadow)")) rt.color_only = VK_NULL_HANDLE;
    return rt.color_only;
}

// Works the shadows of the picture in `rt` out (shadow::Planner) and multiplies them into what is drawn so far.
void VulkanBackend::run_shadow(Target &rt) {
    if (failed_) return;
    end_pass();
    // The size of the maps, when the menu changes it. The kept scenery's map changes too, and is drawn again.
    if (std::exchange(shadow_quality_due_, false) && (shadow_ready_ || shadow_no_maps_) && shadow_->quality_changed()) {
        shadow_ready_ = make_shadow_maps();
        shadow_no_maps_ = !shadow_ready_;
        if (!shadow_ready_) std::fprintf(stderr, "[vulkan] projected shadows: no maps of %u; shadows off\n", static_cast<std::uint32_t>(shadow_->map_size()));
    }
    if (!shadow_->gathered(frame_) || !shadow_setup()) {
        shadow_->invalidate();
        return;
    }
    ask_for_figures();
    shadow::Plan plan;
    {
        const gpu::LateFlips::Scope timed(gpu::LateFlips::kShadowPlan);
        if (!shadow_->plan(rt.address, frame_, plan)) return;
    }
    const shadow::Pass &p = shadow_->pass();
    if (plan.facing_new) {
        // A buffer of its own each time: the one before may still be read by pictures the GPU has not drawn yet.
        Buffer &b = shadow_facing_[p.facing];
        if (b.buffer != VK_NULL_HANDLE) {
            frames_[static_cast<std::size_t>(current_frame_)].garbage.push_back([this, old = b]() mutable { destroy_buffer(old); });
            b = {};
        }
        if (!plan.facing.empty() && create_buffer(plan.facing.size_bytes(), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true, b)) {
            std::memcpy(b.mapped, plan.facing.data(), plan.facing.size_bytes());
        }
    }
    const auto size = static_cast<std::uint32_t>(shadow_->map_size());
    if ((plan.scenery_redraw || plan.scenery_kept) && shadow_seen_.framebuffer == VK_NULL_HANDLE) make_shadow_map(size, shadow_seen_);
    const bool have_seen = shadow_seen_.framebuffer != VK_NULL_HANDLE;
    if (plan.scenery_redraw && have_seen) {
        draw_shadow_map(plan.scenery_pass, plan.scenery, &shadow_seen_);
        ++shadow_scenery_;
    }
    const bool scenery_kept = plan.scenery_kept && have_seen;
    gpu_step(kGpuDrawing);
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    const shadow::Kept &kept = shadow_->kept(p.generation);
    ShadowMap &map = shadow_maps_[p.map];
    if (scenery_kept) {
        // Only where the map was drawn over since the same scenery was copied into it: all of it is 5 bytes for each of up to
        // 64 million texels, for every flip.
        static const bool copy_all = std::getenv("MHF_SHADOW_COPY_ALL") != nullptr; // tests
        if (map.scenery == shadow_scenery_ && !copy_all) map.drawn.rectangles(size, map_rects_);
        else map_rects_.assign(1, {0, 0, size, size});
        for (const bool depth : {false, true}) {
            map_copies_.clear();
            for (const shadow::MapTiles::Rect &r : map_rects_) {
                VkImageCopy copy{};
                copy.srcSubresource = {static_cast<VkImageAspectFlags>(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 0, 1};
                copy.dstSubresource = copy.srcSubresource;
                copy.srcOffset = copy.dstOffset = {static_cast<std::int32_t>(r.x), static_cast<std::int32_t>(r.y), 0};
                copy.extent = {r.width, r.height, 1};
                map_copies_.push_back(copy);
            }
            if (map_copies_.empty()) continue;
            api_.vkCmdCopyImage(cmd, (depth ? shadow_seen_.depth : shadow_seen_.kind).image, VK_IMAGE_LAYOUT_GENERAL, (depth ? map.depth : map.kind).image,
                                VK_IMAGE_LAYOUT_GENERAL, static_cast<std::uint32_t>(map_copies_.size()), map_copies_.data());
        }
        barrier(cmd);
        static const bool check = std::getenv("MHF_SHADOW_COPY_CHECK") != nullptr;
        if (check && !copy_all) check_copy(map, size);
        map.scenery = shadow_scenery_;
        map.drawn.clear();
        mark_drawn(p, kept, map.drawn);
        gpu_step(kGpuMapCopy);
    } else {
        map.scenery = 0;
    }
    shadow::MapGeometry geometry{kept.vertices, kept.ranges};
    draw_shadow_map(p, geometry, nullptr, scenery_kept);
    draw_small_maps(p, geometry);
    static constexpr float same_eye[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    apply_shadow(rt, p, same_eye);
}

// Debugging (MHF_SHADOW_COPY_CHECK=1): the map must be the kept scenery's now, texel for texel, however little was copied.
void VulkanBackend::check_copy(const ShadowMap &map, std::uint32_t size) {
    const VkDeviceSize texels = VkDeviceSize{size} * size, each = shadow_depth_format_ == VK_FORMAT_D32_SFLOAT ? 4 : 2, bytes = texels * (each + 1);
    Buffer both;
    if (!create_buffer(2 * bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, both)) return;
    Frame &f = frames_[static_cast<std::size_t>(current_frame_)];
    const ShadowMap *maps[2] = {&shadow_seen_, &map};
    for (std::size_t i = 0; i < 2; ++i) {
        VkBufferImageCopy copy{};
        copy.bufferOffset = i * bytes;
        copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        copy.imageExtent = {size, size, 1};
        api_.vkCmdCopyImageToBuffer(f.main, maps[i]->depth.image, VK_IMAGE_LAYOUT_GENERAL, both.buffer, 1, &copy);
        copy.bufferOffset += texels * each;
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        api_.vkCmdCopyImageToBuffer(f.main, maps[i]->kind.image, VK_IMAGE_LAYOUT_GENERAL, both.buffer, 1, &copy);
    }
    barrier(f.main);
    std::uint64_t copied = 0;
    for (const shadow::MapTiles::Rect &r : map_rects_) copied += std::uint64_t{r.width} * r.height;
    f.garbage.push_back([this, both, bytes, texels, copied]() mutable {
        static std::uint64_t checks = 0, wrong = 0, part = 0, all = 0;
        if (std::memcmp(both.mapped, both.mapped + bytes, bytes) != 0) ++wrong;
        part += copied, all += texels;
        if (++checks % 30 == 0) {
            std::fprintf(stderr, "[shadow] copy check: %llu maps, %llu differ, %.1f %% copied\n", static_cast<unsigned long long>(checks),
                         static_cast<unsigned long long>(wrong), 100.0 * static_cast<double>(part) / static_cast<double>(all));
        }
        destroy_buffer(both);
    });
}

// Debugging (MHF_SHADOW_MIX_CHECK=1): two factors, the second with the older map looked at only where it can differ.
void VulkanBackend::compare_factors(Buffer pictures, VkDeviceSize bytes) {
    frames_[static_cast<std::size_t>(current_frame_)].garbage.push_back([this, pictures, bytes]() mutable {
        static std::uint64_t checks = 0, texels = 0, one = 0, few = 0, more = 0;
        static int largest = 0;
        const auto *a = pictures.mapped, *b = pictures.mapped + bytes;
        for (VkDeviceSize i = 0; i < bytes; i += 4) {
            int off = 0;
            for (VkDeviceSize k = 0; k < 4; ++k) off = std::max(off, std::abs(static_cast<int>(a[i + k]) - static_cast<int>(b[i + k])));
            largest = std::max(largest, off);
            one += off == 1, few += off > 1 && off <= 4, more += off > 4;
        }
        texels += bytes / 4;
        if (++checks % 60 == 0) {
            const auto share = [](std::uint64_t n) { return 100.0 * static_cast<double>(n) / static_cast<double>(texels); };
            std::fprintf(stderr, "[shadow] mix check: %llu pictures; off by 1 of 255: %.4f %%, by 2 to 4: %.4f %%, by more: %.4f %%, at most %d\n",
                         static_cast<unsigned long long>(checks), share(one), share(few), share(more), largest);
        }
        destroy_buffer(pictures);
    });
}

// Where draw_shadow_map(p, ..., moving_only) draws in the big map.
void VulkanBackend::mark_drawn(const shadow::Pass &p, const shadow::Kept &kept, shadow::MapTiles &out) const {
    const float margin = 4.0f / static_cast<float>(shadow_->map_size()); // two texels
    const float across[3] = {p.right[0] / p.half, p.right[1] / p.half, p.right[2] / p.half}, down[3] = {p.up[0] / p.half, p.up[1] / p.half, p.up[2] / p.half};
    for (const shadow::KeptRange &r : kept.ranges) {
        if (r.player || r.fixed || r.count == 0) continue;
        float low[2] = {1e30f, 1e30f}, high[2] = {-1e30f, -1e30f};
        const float *v = kept.vertices.data() + static_cast<std::size_t>(r.first) * 5u;
        for (std::uint32_t i = 0; i < r.count; ++i, v += 5) {
            const float d[3] = {v[0] - p.center[0], v[1] - p.center[1], v[2] - p.center[2]};
            const float x = d[0] * across[0] + d[1] * across[1] + d[2] * across[2], y = d[0] * down[0] + d[1] * down[1] + d[2] * down[2];
            low[0] = std::min(low[0], x), high[0] = std::max(high[0], x);
            low[1] = std::min(low[1], y), high[1] = std::max(high[1], y);
        }
        out.mark(low[0], low[1], high[0], high[1], margin);
    }
}

// A map's geometry into this frame's memory, once. False: there is none.
bool VulkanBackend::upload_map_geometry(shadow::MapGeometry &geometry) {
    if (geometry.uploaded) return shadow_geometry_.data != nullptr;
    if (geometry.vertices.empty()) return false;
    shadow_geometry_ = allocate(geometry.vertices.size_bytes(), 16);
    if (shadow_geometry_.data != nullptr) std::memcpy(shadow_geometry_.data, geometry.vertices.data(), geometry.vertices.size_bytes());
    geometry.uploaded = true;
    return shadow_geometry_.data != nullptr;
}

// The pieces into the map whose pass is open, with the pipeline, its uniforms and its vertices bound.
void VulkanBackend::draw_map_pieces(std::span<const shadow::KeptRange> pieces) {
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    VkDescriptorSet bound{};
    for (const shadow::KeptRange &r : pieces) {
        ShadowPieceConstants k{};
        k.alpha[0] = r.texture != 0 ? r.func : 1;
        std::copy(r.xform, r.xform + 4, k.uv_xform);
        k.alpha[1] = r.ref;
        k.alpha[2] = r.mask;
        k.alpha[3] = r.clamp_s;
        k.other[0] = r.clamp_t;
        k.other[1] = r.scenery ? 1 : 0;
        const VkDescriptorSet set =
            descriptor_for(r.texture != 0 ? reinterpret_cast<VkImageView>(r.texture) : fallback_texture_.view, samplers_[0]);
        if (set == VK_NULL_HANDLE) continue;
        if (set != bound) {
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 1, &set, 0, nullptr);
            bound = set;
        }
        api_.vkCmdPushConstants(cmd, shadow_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof k, &k);
        api_.vkCmdDraw(cmd, r.count, 1, r.first, 0);
    }
}

// Draws a map for `p` from the eye space of its picture: `into` (the kept scenery's), or the pass's, without the pieces that
// are on small maps alone. `moving_only` draws over the kept scenery's map copied in, without its fixed pieces.
void VulkanBackend::draw_shadow_map(const shadow::Pass &p, shadow::MapGeometry &geometry, ShadowMap *into, bool moving_only) {
    ShadowMap &map = into != nullptr ? *into : shadow_maps_[p.map];
    if (map.framebuffer == VK_NULL_HANDLE) return;
    end_pass();
    gpu_step(kGpuDrawing);
    const std::uint32_t size = map.kind.width;
    ShadowUniforms u{};
    std::copy(p.center, p.center + 3, u.center);
    std::copy(p.right, p.right + 3, u.right);
    std::copy(p.up, p.up + 3, u.up);
    std::copy(p.dir, p.dir + 3, u.dir);
    u.half_side[0] = u.half_side[1] = p.half;
    u.half_side[2] = p.half * 3.0f;
    // 30 world units with the biggest map: the depth spans 6 half sides, and a coarser map needs more.
    u.right[3] = 30.0f * 8192.0f / static_cast<float>(size) / (6.0f * p.half);
    VkDescriptorSet uniform_set{};
    std::uint32_t offset = 0;
    if (!shadow_uniforms(u, uniform_set, offset)) return;
    shadow::draw_calls(geometry.ranges, false, moving_only, map_calls_);
    // Upload at the first pass that draws this geometry. Empty maps are still cleared below.
    const bool drawn = !map_calls_.empty() && upload_map_geometry(geometry);
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    auto info = vk::make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    info.renderPass = shadow_map_pass_;
    info.framebuffer = map.framebuffer;
    info.renderArea = {{0, 0}, {size, size}};
    api_.vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    const VkRect2D whole{{0, 0}, {size, size}};
    if (!moving_only) {
        VkClearAttachment clears[2]{};
        clears[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        clears[0].colorAttachment = 0;
        clears[1].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        clears[1].clearValue.depthStencil = {1.0f, 0};
        const VkClearRect rect{whole, 0, 1};
        api_.vkCmdClearAttachments(cmd, 2, clears, 1, &rect);
    }
    if (drawn) {
        api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_map_pipeline_);
        const VkViewport viewport{0.0f, 0.0f, static_cast<float>(size), static_cast<float>(size), 0.0f, 1.0f};
        api_.vkCmdSetViewport(cmd, 0, 1, &viewport);
        api_.vkCmdSetScissor(cmd, 0, 1, &whole);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &uniform_set, 1, &offset);
        api_.vkCmdBindVertexBuffers(cmd, 0, 1, &shadow_geometry_.buffer, &shadow_geometry_.offset);
        draw_map_pieces(map_calls_);
    }
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
    gpu_step(into != nullptr ? kGpuSceneryMap : kGpuMap);
}

// The player's own map and those of the characters near the camera, each into its field of the atlas, in one pass.
void VulkanBackend::draw_small_maps(const shadow::Pass &p, shadow::MapGeometry &geometry) {
    struct Field {
        const float *center;
        float half;
    };
    std::array<Field, shadow::kFields> fields{};
    fields[0] = {p.player_center, p.player_half};
    for (std::size_t i = 1; i < fields.size(); ++i) fields[i] = {p.fields[i].center, p.fields[i].half};
    std::array<VkDescriptorSet, shadow::kFields> sets{};
    std::array<std::uint32_t, shadow::kFields> offsets{};
    std::array<VkClearRect, shadow::kFields> cleared{};
    std::uint32_t used = 0;
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (fields[i].half <= 0.0f) continue;
        ShadowUniforms u{};
        std::copy_n(fields[i].center, 3, u.center);
        std::copy(p.right, p.right + 3, u.right);
        std::copy(p.up, p.up + 3, u.up);
        std::copy(p.dir, p.dir + 3, u.dir);
        u.half_side[0] = u.half_side[1] = fields[i].half;
        u.half_side[2] = fields[i].half * 3.0f;
        u.right[3] = 30.0f / (6.0f * fields[i].half);
        if (!shadow_uniforms(u, sets[i], offsets[i])) return;
        const shadow::FieldRect rect = shadow::field_rect(static_cast<int>(i));
        const auto side = static_cast<std::uint32_t>(rect.size);
        cleared[used++] = {{{rect.x, rect.y}, {side, side}}, 0, 1};
    }
    if (used == 0 || shadow_small_.framebuffer == VK_NULL_HANDLE) return;
    // An in-between picture draws these maps again in the middle of its own pass: end that first (a render pass
    // begun inside another is invalid; lavapipe let it through, RADV crashed at the second end).
    end_pass();
    gpu_step(kGpuDrawing);
    shadow::field_calls(geometry.ranges, map_calls_);
    const bool drawn = !map_calls_.empty() && upload_map_geometry(geometry);
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    auto info = vk::make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    info.renderPass = shadow_map_pass_;
    info.framebuffer = shadow_small_.framebuffer;
    info.renderArea = {{0, 0}, {static_cast<std::uint32_t>(shadow::kAtlasSize), static_cast<std::uint32_t>(shadow::kAtlasSize)}};
    api_.vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    // Only the depth is read, and only the fields in use.
    VkClearAttachment clear{};
    clear.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    clear.clearValue.depthStencil = {1.0f, 0};
    api_.vkCmdClearAttachments(cmd, 1, &clear, used, cleared.data());
    if (drawn) {
        api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_map_pipeline_);
        api_.vkCmdBindVertexBuffers(cmd, 0, 1, &shadow_geometry_.buffer, &shadow_geometry_.offset);
        const std::span<const shadow::KeptRange> calls(map_calls_);
        for (std::size_t first = 0, last = 0; first < calls.size(); first = last) {
            const auto field = static_cast<std::size_t>(calls[first].field);
            while (last < calls.size() && calls[last].field == calls[first].field) ++last;
            if (field >= fields.size() || fields[field].half <= 0.0f) continue;
            const shadow::FieldRect rect = shadow::field_rect(calls[first].field);
            const VkViewport viewport{static_cast<float>(rect.x), static_cast<float>(rect.y), static_cast<float>(rect.size), static_cast<float>(rect.size), 0.0f, 1.0f};
            api_.vkCmdSetViewport(cmd, 0, 1, &viewport);
            // A rim stays empty, so that the samples at a field's edge find nothing of the one beside it.
            constexpr int kRim = 4;
            const auto inner = static_cast<std::uint32_t>(rect.size - 2 * kRim);
            const VkRect2D scissor{{rect.x + kRim, rect.y + kRim}, {inner, inner}};
            api_.vkCmdSetScissor(cmd, 0, 1, &scissor);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &sets[field], 1, &offsets[field]);
            draw_map_pieces(calls.subspan(first, last - first));
        }
    }
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
    gpu_step(kGpuSmallMaps);
}

// How many characters get a small map of their own: with three or four players the GPU has less time for each. The large ones,
// the monsters', stay: in the big map, which changes 30 times a second, a fast one has two shadows half as dark in the pictures
// between, and one in the flip's: it flickered.
// MHF_SHADOW_FIGURES=0: none; =ab: with and without in turns of three seconds, and with MHF_VK_GPU_STEPS what the GPU's steps
// took in each ("[lab] variant 1": with, 0: without); =large: the same with the large one alone.
void VulkanBackend::ask_for_figures() {
    const char *asked = std::getenv("MHF_SHADOW_FIGURES");
    const bool off = asked != nullptr && std::strcmp(asked, "0") == 0, large_turns = asked != nullptr && std::strcmp(asked, "large") == 0;
    const bool turns = asked != nullptr && (std::strcmp(asked, "ab") == 0 || large_turns) && std::getenv("MHF_FIRE_TURNS") == nullptr;
    bool on = !off;
    if (turns) { // by the clock, so that all players' renderers change together: they share the GPU's time
        const int turn = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(Clock::now().time_since_epoch()).count() / 3 % 2);
        if (turn != figures_shown_) {
            if (gpu_steps_.on && figures_shown_ >= 0) gpu_steps_.report(figures_shown_);
            figures_shown_ = turn;
        }
        on = figures_shown_ == 1;
    }
    const bool many = live_->views.load(std::memory_order_relaxed) > 2;
    shadow_->set_figure_fields(!on && !large_turns ? 0 : many ? 4 : shadow::kSmallFields, on ? shadow::kLargeFields : 0);
}

// The shadows into a factor of the picture's size first (at a lower resolution at a big internal one), the surfaces turned
// away from the sun over it, then multiplied into the picture. `eye_to_map` takes this picture's eye space to the map's:
// x' = R * (x - t), with R's rows in its first nine numbers and t in the last three.
int VulkanBackend::shadow_down() const {
    if (shadow_down_asked() > 0) return shadow_down_asked();
    return scale_ >= 9 ? std::min(scale_ / 3, 4) : scale_ >= 2 && (shadow_half_ || !shadows_whole()) ? 2 : 1;
}

void VulkanBackend::apply_shadow(Target &rt, const shadow::Pass &p, const float *eye_to_map, const float *proj,
                                 const shadow::Pass *older, const float *older_eye_to_map, float share) {
    if (!shadow_ready_ || failed_ || rt.framebuffer == VK_NULL_HANDLE) return;
    end_pass();
    draw_masks();
    gpu_step(kGpuDrawing);
    const std::uint32_t full_w = rt.width * static_cast<std::uint32_t>(scale_), full_h = rt.height * static_cast<std::uint32_t>(scale_);
    // At a small internal resolution there is nothing to spare. At a big one (9 times the PSP's and over) the shadows are
    // worked out at a third or a quarter of it each way: their edges come back to full size by the depth of each pixel.
    // Two players' pictures, each smaller than one player's, have theirs at full size: as many pixels as one player's at half.
    // (Unless the GPU has no time left for that: ShadowLoad.)
    const bool either = shadow_down_asked() <= 0 && shadows_whole() && scale_ >= 2, halved = either && shadow_half_;
    const int down = shadow_down();
    const auto part = [](std::uint32_t size, int by) { return (size + static_cast<std::uint32_t>(by) - 1u) / static_cast<std::uint32_t>(by); };
    const std::uint32_t w = part(full_w, down), h = part(full_h, down);
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    const auto sized = [&](Image &image, VkFramebuffer &framebuffer, std::uint32_t width, std::uint32_t height, VkFormat format, VkRenderPass pass) {
        if (image.width == width && image.height == height && framebuffer != VK_NULL_HANDLE) return true;
        drop_framebuffer(framebuffer);
        discard_image(image);
        if (!create_image(width, height, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, image)) {
            memory_short_ = true;
            return false;
        }
        auto fb = vk::make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fb.renderPass = pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &image.view;
        fb.width = width;
        fb.height = height;
        fb.layers = 1;
        if (!vk::check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &framebuffer), "vkCreateFramebuffer (shade)")) {
            framebuffer = VK_NULL_HANDLE;
            return false;
        }
        initialize_layout(cmd, image.image, VK_IMAGE_ASPECT_COLOR_BIT);
        barrier(cmd);
        return true;
    };
    const std::size_t size_now = halved ? 1u : 0u;
    for (std::size_t i = 0; i < 2; ++i) {
        if (i != size_now && !either) { // no other size to change to
            drop_framebuffer(shadow_factor_fbs_[i]);
            drop_framebuffer(shadow_soft_fbs_[i]);
            discard_image(shadow_factors_[i]);
            discard_image(shadow_softs_[i]);
            continue;
        }
        const std::uint32_t wide = either ? part(full_w, i == 1 ? 2 : 1) : w, high = either ? part(full_h, i == 1 ? 2 : 1) : h;
        if (!sized(shadow_factors_[i], shadow_factor_fbs_[i], wide, high, kColorFormat, shadow_color_pass_) ||
            !sized(shadow_softs_[i], shadow_soft_fbs_[i], wide, high, kColorFormat, shadow_color_pass_)) {
            return;
        }
    }
    Image &shadow_factor = shadow_factors_[size_now], &shadow_soft = shadow_softs_[size_now];
    const VkFramebuffer shadow_factor_fb = shadow_factor_fbs_[size_now], shadow_soft_fb = shadow_soft_fbs_[size_now];
    const VkFramebuffer target_fb = color_framebuffer(rt);
    if (target_fb == VK_NULL_HANDLE) return;
    ShadowUniforms u{};
    std::copy(p.center, p.center + 3, u.center);
    u.center[3] = p.player_half;
    std::copy(p.right, p.right + 3, u.right);
    std::copy(p.up, p.up + 3, u.up);
    u.up[3] = p.darkness;
    std::copy(p.dir, p.dir + 3, u.dir);
    u.dir[3] = static_cast<float>(scale_);
    u.half_side[0] = u.half_side[1] = p.half;
    u.half_side[2] = p.half * 3.0f;
    // Debugging: MHF_SHADOW_WITHOUT=<sum>: leaves out 1 the player's own shadow, 2 the big map's, 4 the surfaces turned away, 8 what effects take off.
    static const int without = std::getenv("MHF_SHADOW_WITHOUT") != nullptr ? std::atoi(std::getenv("MHF_SHADOW_WITHOUT")) : 0;
    if ((without & 1) != 0) u.center[3] = 0.0f;
    // The characters' fields of the atlas, one after the other.
    for (int field = 1; field < shadow::kFields && (without & 1) == 0; ++field) {
        const shadow::Pass::Field &f = p.fields[field];
        if (f.half <= 0.0f || u.figures[0] >= shadow::kMostFigures) continue;
        const std::int32_t at = u.figures[0]++;
        const float *axes[3] = {p.right, p.up, p.dir};
        for (int k = 0; k < 3; ++k) {
            u.figure[at][k] = 0.0f;
            for (int j = 0; j < 3; ++j) u.figure[at][k] += (f.center[j] - p.center[j]) * axes[k][j];
        }
        u.figure[at][3] = f.half;
        const shadow::FieldRect rect = shadow::field_rect(field);
        u.figure_at[at][0] = static_cast<float>(rect.x) / shadow::kAtlasSize;
        u.figure_at[at][1] = static_cast<float>(rect.y) / shadow::kAtlasSize;
        u.figure_at[at][2] = f.tight;
        // As sharp as the player's, 3.9 units of the world, or as soft as the big map's one texel and a half.
        const float texel = 2.0f * f.half / static_cast<float>(rect.size), big = 2.0f * p.half / static_cast<float>(shadow_->map_size());
        const float sharp = std::max(3.9f / texel, 1.5f), soft = std::clamp(1.5f * big / texel, sharp, 8.0f);
        u.figure_at[at][3] = sharp + (soft - sharp) * f.soft;
    }
    if ((without & 2) != 0) u.half_side[0] = u.half_side[1] = 1e-6f;
    // Shade begins at this gap and is whole at twice it (shadow_factor.frag), where the OpenGL renderer has it whole at kBias: so
    // half of that. With all of it, what lies low (firewood on the ground beneath it) had none.
    u.half_side[3] = shadow::Planner::kBias * 0.5f;
    std::copy(p.player_center, p.player_center + 3, u.player_center);
    u.player_center[3] = p.drop;
    if (proj == nullptr) proj = p.proj;
    std::copy(proj, proj + 4, u.proj);
    u.proj_z_vz[0] = proj[4];
    u.proj_z_vz[1] = proj[5];
    u.proj_z_vz[2] = p.vz[0];
    u.proj_z_vz[3] = p.vz[1];
    std::copy(p.vp, p.vp + 4, u.vp);
    u.size[0] = static_cast<float>(w);
    u.size[1] = static_cast<float>(h);
    u.size[2] = static_cast<float>(rt.width);
    u.size[3] = static_cast<float>(rt.height);
    std::copy(eye_to_map, eye_to_map + 3, u.rc0);
    std::copy(eye_to_map + 3, eye_to_map + 6, u.rc1);
    std::copy(eye_to_map + 6, eye_to_map + 9, u.rc2);
    std::copy(eye_to_map + 9, eye_to_map + 12, u.t);
    u.rc0[3] = shadow::Planner::kSoft;
    const float *f = p.facing_motion;
    std::copy(f, f + 3, u.f0);
    std::copy(f + 3, f + 6, u.f1);
    std::copy(f + 6, f + 9, u.f2);
    std::copy(f + 9, f + 12, u.ft);
    std::copy(p.fog, p.fog + 3, u.fog);
    u.fog[3] = ao_strength_ * 2.0f * std::clamp(live_->shadow_strength.load(std::memory_order_relaxed), 0.0f, 1.0f); // the darkness slider's too
    u.rc1[3] = ao_radius_;
    u.ints[0] = down;
    u.ints[1] = std::max(1, scale_ / (2 * down));
    // An in-between picture takes its flip's mask (the next flip's is drawn into the other meanwhile).
    const bool between = &rt == &scratch_;
    const std::uint64_t mask_frame = between ? flip_.frame : frame_;
    const Image &mask = shadow_masks_[mask_frame % 2u];
    const int mask_down = shadow_mask_downs_[mask_frame % 2u];
    const bool masked = shadow_mask_frames_[mask_frame % 2u] == mask_frame &&
                        (between || shadow_mask_depths_[mask_frame % 2u] == rt.depth.view) && mask.width == part(full_w, mask_down) &&
                        mask.height == part(full_h, mask_down) && mask.view != VK_NULL_HANDLE;
    u.ints[2] = masked && (without & 8) == 0 ? mask_down : 0;
    ShadowUniforms clearing = u;
    clearing.ints[3] = 1;
    VkDescriptorSet uniform_set{}, clear_set{};
    std::uint32_t offset = 0, clear_offset = 0;
    if (!shadow_uniforms(u, uniform_set, offset) || !shadow_uniforms(clearing, clear_set, clear_offset)) return;
    // Linear where the OpenGL renderer filters (the maps, as its depth textures), where the format allows it.
    const VkSampler nearest = samplers_[2 | 4];
    const bool linear_depth = c_->format_supports(shadow_depth_format_, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    const VkSampler map_sampler = samplers_[(linear_depth ? 1u : 0u) | 2u | 4u];
    const VkDescriptorSet depth_set = descriptor_for(rt.depth.view, nearest);
    const VkDescriptorSet factor_sets[4] = {depth_set, descriptor_for(shadow_maps_[p.map].depth.view, map_sampler),
                                           descriptor_for(shadow_maps_[p.map].kind.view, samplers_[1 | 2 | 4]),
                                           descriptor_for(shadow_small_.depth.view, map_sampler)};
    for (const VkDescriptorSet set : factor_sets) {
        if (set == VK_NULL_HANDLE) return;
    }
    const auto begin = [&](VkFramebuffer framebuffer, std::uint32_t width, std::uint32_t height, bool depths = false) {
        auto info = vk::make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
        info.renderPass = depths ? ao_depth_pass_ : shadow_color_pass_;
        info.framebuffer = framebuffer;
        info.renderArea = {{0, 0}, {width, height}};
        api_.vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
        const VkViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        api_.vkCmdSetViewport(cmd, 0, 1, &viewport);
        const VkRect2D scissor{{0, 0}, {width, height}};
        api_.vkCmdSetScissor(cmd, 0, 1, &scissor);
    };
    // MHF_SHADOW_KEPT=1: most of an in-between picture was in the flip's, or in the one's before: what those worked out is looked
    // up, and only what is not found there worked out again. Off: it finds a point by where it lies, and what moves by itself (a
    // walking hunter, small monsters, grass) got the shade of the pose it had left, in specks that came and went 30 times a second
    // (PS5, 2026-12-24: 500 specks on the hunter a quarter of the way, 282 at the flip; without it 280 and 278). It saved
    // 0.5 ms of 3.7 a picture.
    static const bool keeping = std::getenv("MHF_SHADOW_KEPT") != nullptr && std::atoi(std::getenv("MHF_SHADOW_KEPT")) != 0;
    static const bool lab_kept = std::getenv("MHF_VK_LAB_KEPT") != nullptr; // MHF_VK_LAB's variant 1: as with 0
    const auto kept_of = [&](const shadow::Pass &pass) -> ShadeKept * {
        ShadeKept &k = shade_kept_[pass.generation % shade_kept_.size()];
        return keeping && !(lab_kept && lab_turn_ == 1) && k.generation == pass.generation && k.factor.width == w && k.factor.height == h ? &k : nullptr;
    };
    const auto look_up = [](ShadowUniforms &to, const shadow::Pass &pass) { // where kept_at() finds them
        to.ints[3] = 3;
        std::copy(pass.proj, pass.proj + 4, to.f0);
        to.f1[0] = pass.proj[4];
        to.f1[1] = pass.proj[5];
        std::copy(pass.vp, pass.vp + 4, to.f2);
    };
    ShadeKept *kept = between ? kept_of(p) : nullptr;
    if (!between && keeping && interpolate_) {
        ShadeKept &k = shade_kept_[p.generation % shade_kept_.size()];
        k.generation = 0;
        ShadowUniforms keep = u;
        keep.center[3] = 0.0f; // the player's shadow follows it: not kept
        keep.figures[0] = 0;   // nor the characters'
        keep.ints[3] = 4;
        VkDescriptorSet keep_set{};
        std::uint32_t keep_offset = 0;
        if (sized(k.factor, k.factor_fb, w, h, kColorFormat, shadow_color_pass_) && shadow_uniforms(keep, keep_set, keep_offset)) {
            begin(k.factor_fb, w, h);
            api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_factor_pipeline_);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &keep_set, 1, &keep_offset);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 4, factor_sets, 0, nullptr);
            api_.vkCmdDraw(cmd, 4, 1, 0, 0);
            api_.vkCmdEndRenderPass(cmd);
            barrier(cmd);
            gpu_step(kGpuFactor);
            k.generation = p.generation;
            k.with_ao = false;
            kept = &k;
        }
    }
    // The factor, then the surfaces turned away from the sun against the scene's depth (the darker of the two wins), then the
    // listed pieces of the air, on which no shadow falls (the factor's alpha stays: it says how much to blur).
    begin(shadow_factor_fb, w, h);
    // An in-between picture: the factor with the shown flip's map, the flip before's mixed over it by what is left
    // of the way (a moving monster's shadow on itself and the ground goes with it), both without the player's own map,
    // which follows the player to this moment already: it goes over them last, the darker wins.
    bool mixed = false;
    const bool two = older != nullptr && older_eye_to_map != nullptr && older->valid && older->map != p.map && share < 1.0f;
    if (two || kept != nullptr) {
        if (!two) older = &p, older_eye_to_map = eye_to_map; // its own alone
        ShadowUniforms uo = u, un = u, up = u;
        std::copy(older->center, older->center + 3, uo.center);
        std::copy(older->right, older->right + 3, uo.right);
        std::copy(older->up, older->up + 3, uo.up);
        std::copy(older->dir, older->dir + 3, uo.dir);
        uo.half_side[0] = uo.half_side[1] = (without & 2) != 0 ? 1e-6f : older->half;
        uo.half_side[2] = older->half * 3.0f;
        std::copy(older_eye_to_map, older_eye_to_map + 3, uo.rc0);
        std::copy(older_eye_to_map + 3, older_eye_to_map + 6, uo.rc1);
        std::copy(older_eye_to_map + 6, older_eye_to_map + 9, uo.rc2);
        std::copy(older_eye_to_map + 9, older_eye_to_map + 12, uo.t);
        uo.center[3] = un.center[3] = 0.0f;              // no player
        uo.figures[0] = un.figures[0] = 0;               // nor the characters with a small map
        // The same kept scenery in both: they differ only where either was drawn over it.
        static const bool mix_all = std::getenv("MHF_SHADOW_MIX_ALL") != nullptr; // tests
        const ShadowMap &now_map = shadow_maps_[p.map], &older_map = shadow_maps_[older->map];
        if (now_map.scenery != 0 && now_map.scenery == older_map.scenery && !mix_all) {
            uo.ints[3] = 2;
            for (std::size_t i = 0; i < shadow::MapTiles::kSide; ++i) uo.tiles[i] = now_map.drawn.rows()[i] | older_map.drawn.rows()[i];
        }
        up.half_side[0] = up.half_side[1] = 1e-6f;       // only the small maps: every point outside the big one
        const ShadowUniforms newer_whole = un, older_whole = uo; // for the check below
        const ShadeKept *kept_before = two ? kept_of(*older) : nullptr;
        if (kept != nullptr) look_up(un, p);
        if (kept_before != nullptr) look_up(uo, *older);
        VkDescriptorSet newer_sets[4] = {factor_sets[0], factor_sets[1], factor_sets[2], kept != nullptr ? descriptor_for(kept->factor.view, nearest) : factor_sets[3]};
        if (newer_sets[3] == VK_NULL_HANDLE) return;
        VkDescriptorSet older_set{}, newer_set{}, player_set{};
        std::uint32_t older_offset = 0, newer_offset = 0, player_offset = 0;
        const VkDescriptorSet older_sets[4] = {depth_set, descriptor_for(shadow_maps_[older->map].depth.view, map_sampler),
                                               descriptor_for(shadow_maps_[older->map].kind.view, samplers_[1 | 2 | 4]),
                                               kept_before != nullptr ? descriptor_for(kept_before->factor.view, nearest) : factor_sets[3]};
        if (older_sets[3] != VK_NULL_HANDLE && older_sets[1] != VK_NULL_HANDLE && older_sets[2] != VK_NULL_HANDLE && shadow_uniforms(uo, older_set, older_offset) &&
            shadow_uniforms(un, newer_set, newer_offset) && shadow_uniforms(up, player_set, player_offset)) {
            const auto both = [&](const VkDescriptorSet &newer_from, const std::uint32_t &newer_at, const VkDescriptorSet &from, const std::uint32_t &at) {
                api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_factor_pipeline_);
                api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &newer_from, 1, &newer_at);
                api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 4, newer_sets, 0, nullptr);
                api_.vkCmdDraw(cmd, 4, 1, 0, 0);
                gpu_step(kGpuFactor);
                if (!two) return;
                api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_factor_mix_pipeline_);
                const float rest = 1.0f - share, constants[4] = {rest, rest, rest, rest};
                api_.vkCmdSetBlendConstants(cmd, constants);
                api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &from, 1, &at);
                api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 4, older_sets, 0, nullptr);
                api_.vkCmdDraw(cmd, 4, 1, 0, 0);
            };
            // Debugging (MHF_SHADOW_MIX_CHECK=1): worked out the long way too, and compared.
            static const bool check = std::getenv("MHF_SHADOW_MIX_CHECK") != nullptr;
            if (check && two) {
                VkDescriptorSet set{}, newer_all{};
                std::uint32_t at = 0, newer_all_at = 0;
                Buffer pictures;
                const VkDeviceSize bytes = VkDeviceSize{w} * h * 4u;
                if (shadow_uniforms(older_whole, set, at) && shadow_uniforms(newer_whole, newer_all, newer_all_at) && create_buffer(2 * bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, pictures)) {
                    for (std::size_t round = 0; round < 2; ++round) {
                        if (round == 0) both(newer_all, newer_all_at, set, at);
                        else both(newer_set, newer_offset, older_set, older_offset);
                        api_.vkCmdEndRenderPass(cmd);
                        barrier(cmd);
                        VkBufferImageCopy copy{};
                        copy.bufferOffset = round * bytes;
                        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                        copy.imageExtent = {w, h, 1};
                        api_.vkCmdCopyImageToBuffer(cmd, shadow_factor.image, VK_IMAGE_LAYOUT_GENERAL, pictures.buffer, 1, &copy);
                        barrier(cmd);
                        begin(shadow_factor_fb, w, h);
                    }
                    compare_factors(pictures, bytes);
                }
            }
            both(newer_set, newer_offset, older_set, older_offset);
            gpu_step(kGpuFactorOlder);
            if (up.center[3] > 0.0f || up.figures[0] != 0) {
                api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_factor_min_pipeline_);
                api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &player_set, 1, &player_offset);
                api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 4, factor_sets, 0, nullptr);
                api_.vkCmdDraw(cmd, 4, 1, 0, 0);
            }
            gpu_step(kGpuFactorPlayer);
            mixed = true;
        }
    }
    if (!mixed) {
        api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_factor_pipeline_);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &uniform_set, 1, &offset);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 4, factor_sets, 0, nullptr);
        api_.vkCmdDraw(cmd, 4, 1, 0, 0);
        gpu_step(kGpuFactor);
    }
    const Buffer &facing = shadow_facing_[p.facing];
    const auto facing_count = static_cast<std::uint32_t>(std::max(0, shadow_->facing_count(p.facing)));
    const auto clear_count = static_cast<std::uint32_t>(std::max(0, shadow_->clear_count(p.facing)));
    if (facing.buffer != VK_NULL_HANDLE && (facing_count != 0 || clear_count != 0) && (without & 4) == 0) {
        const VkDeviceSize zero = 0;
        api_.vkCmdBindVertexBuffers(cmd, 0, 1, &facing.buffer, &zero);
        if (facing_count != 0) {
            api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_facing_pipeline_);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &uniform_set, 1, &offset);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 1, &depth_set, 0, nullptr);
            api_.vkCmdDraw(cmd, facing_count, 1, 0, 0);
        }
        if (clear_count != 0) {
            api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_clear_pipeline_);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &clear_set, 1, &clear_offset);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 1, &depth_set, 0, nullptr);
            api_.vkCmdDraw(cmd, clear_count, 1, facing_count, 0);
        }
    }
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
    gpu_step(kGpuFacing);
    // Ambient occlusion at the factor's size, into an image of its own.
    VkDescriptorSet ao_sets[2] = {depth_set, VK_NULL_HANDLE};
    // At half the factor's size each way (a quarter of its pixels): it changes slowly across the picture. It keeps its size when
    // the GPU's load halves the factor's: nobody should see the occlusion change.
    static const int ao_asked = std::getenv("MHF_AO_DOWN") != nullptr ? std::clamp(std::atoi(std::getenv("MHF_AO_DOWN")), 1, 8) : 0; // tests
    const int ao_down = ao_asked > 0 ? ao_asked : halved ? 1 : 2;
    const std::uint32_t ao_w = (w + static_cast<std::uint32_t>(ao_down) - 1u) / static_cast<std::uint32_t>(ao_down);
    const std::uint32_t ao_h = (h + static_cast<std::uint32_t>(ao_down) - 1u) / static_cast<std::uint32_t>(ao_down);
    ShadowUniforms ao_uniforms = u;
    ao_uniforms.ints[0] = ao_down * down;
    VkDescriptorSet ao_uniform_set{};
    std::uint32_t ao_offset = 0;
    bool ao = ao_strength_ > 0.0f && live_->ambient_occlusion.load(std::memory_order_relaxed) && ao_pipeline_ != VK_NULL_HANDLE &&
              ao_blur_pipeline_ != VK_NULL_HANDLE;
    const bool ao_kept = ao && between && kept != nullptr && kept->with_ao && kept->ao.width == ao_w && kept->ao.height == ao_h;
    if (ao_kept) look_up(ao_uniforms, p);
    ao = ao && shadow_uniforms(ao_uniforms, ao_uniform_set, ao_offset);
    ao = ao && sized(ao_depth_, ao_depth_fb_, ao_w, ao_h, VK_FORMAT_R32_SFLOAT, ao_depth_pass_) && sized(ao_[0], ao_fbs_[0], ao_w, ao_h, kColorFormat, shadow_color_pass_) &&
         sized(ao_[1], ao_fbs_[1], ao_w, ao_h, kColorFormat, shadow_color_pass_);
    const VkDescriptorSet small_depth = ao ? descriptor_for(ao_depth_.view, nearest) : VK_NULL_HANDLE;
    ao = ao && small_depth != VK_NULL_HANDLE;
    if (ao) {
        begin(ao_depth_fb_, ao_w, ao_h, true);
        api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ao_depth_pipeline_);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &ao_uniform_set, 1, &ao_offset);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 1, &depth_set, 0, nullptr);
        api_.vkCmdDraw(cmd, 4, 1, 0, 0);
        api_.vkCmdEndRenderPass(cmd);
        barrier(cmd);
        const VkDescriptorSet ao_from[2] = {small_depth, descriptor_for(ao_kept ? kept->ao.view : fallback_texture_.view, nearest)};
        if (ao_from[1] == VK_NULL_HANDLE) return;
        begin(ao_fbs_[0], ao_w, ao_h);
        api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ao_pipeline_);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &ao_uniform_set, 1, &ao_offset);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 2, ao_from, 0, nullptr);
        api_.vkCmdDraw(cmd, 4, 1, 0, 0);
        api_.vkCmdEndRenderPass(cmd);
        barrier(cmd);
        gpu_step(kGpuAo);
        // Averaged across into the second, then down, back into the first.
        ao_sets[1] = descriptor_for(ao_[0].view, nearest);
        const VkDescriptorSet from[2] = {ao_sets[1], descriptor_for(ao_[1].view, nearest)};
        ao = from[0] != VK_NULL_HANDLE && from[1] != VK_NULL_HANDLE;
        for (int i = 0; i < 2 && ao && !ao_kept; ++i) { // what was kept is averaged already
            ShadowUniforms way = ao_uniforms;
            way.ints[1] = i;
            VkDescriptorSet way_set{};
            std::uint32_t way_offset = 0;
            ao = shadow_uniforms(way, way_set, way_offset);
            if (!ao) break;
            begin(ao_fbs_[1 - i], ao_w, ao_h);
            api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, ao_blur_pipeline_);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &way_set, 1, &way_offset);
            api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 1, &from[i], 0, nullptr);
            api_.vkCmdDraw(cmd, 4, 1, 0, 0);
            api_.vkCmdEndRenderPass(cmd);
            barrier(cmd);
        }
    }
    if (ao && !between && kept != nullptr && sized(kept->ao, kept->ao_fb, ao_w, ao_h, kColorFormat, shadow_color_pass_)) {
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.extent = {ao_w, ao_h, 1};
        api_.vkCmdCopyImage(cmd, ao_[0].image, VK_IMAGE_LAYOUT_GENERAL, kept->ao.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        barrier(cmd);
        kept->with_ao = true;
    }
    gpu_step(kGpuAoBlur);
    // Blurred and put together at the factor's size, then multiplied into the picture's colour (its alpha stays), its depth read.
    ShadowUniforms applying = u;
    applying.ints[3] = ao ? ao_down * down : 0;
    VkDescriptorSet apply_set{};
    std::uint32_t apply_offset = 0;
    if (!shadow_uniforms(applying, apply_set, apply_offset)) return;
    const VkDescriptorSet none = descriptor_for(fallback_texture_.view, nearest);
    const VkDescriptorSet soft_sets[4] = {depth_set, descriptor_for(shadow_factor.view, nearest), masked ? descriptor_for(mask.view, nearest) : none, ao ? ao_sets[1] : none};
    const VkDescriptorSet apply_sets[4] = {depth_set, descriptor_for(shadow_soft.view, nearest), none, none};
    if (soft_sets[1] == VK_NULL_HANDLE || soft_sets[2] == VK_NULL_HANDLE || soft_sets[3] == VK_NULL_HANDLE || apply_sets[1] == VK_NULL_HANDLE || apply_sets[2] == VK_NULL_HANDLE || apply_sets[3] == VK_NULL_HANDLE) return;
    begin(shadow_soft_fb, w, h);
    api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_soft_pipeline_);
    api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &apply_set, 1, &apply_offset);
    api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 4, soft_sets, 0, nullptr);
    api_.vkCmdDraw(cmd, 4, 1, 0, 0);
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
    gpu_step(kGpuSoft);
    begin(target_fb, std::min(full_w, rt.color.width), std::min(full_h, rt.color.height));
    // Debugging: MHF_SHADOW_ONLY=1 shows the shade alone, on white (with MHF_VK_DUMP: what flickers in it, textures aside).
    static const bool shade_only = std::getenv("MHF_SHADOW_ONLY") != nullptr;
    if (shade_only) {
        VkClearAttachment white{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
        for (float &c : white.clearValue.color.float32) c = 1.0f;
        const VkClearRect all{{{0, 0}, {std::min(full_w, rt.color.width), std::min(full_h, rt.color.height)}}, 0, 1};
        api_.vkCmdClearAttachments(cmd, 1, &white, 1, &all);
    }
    api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_apply_pipeline_);
    api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 0, 1, &apply_set, 1, &apply_offset);
    api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadow_layout_, 1, 4, apply_sets, 0, nullptr);
    api_.vkCmdDraw(cmd, 4, 1, 0, 0);
    api_.vkCmdEndRenderPass(cmd);
    barrier(cmd);
    gpu_step(kGpuApply);
}

// Draws a see-through effect's batch (just drawn into `rt` with `setup`) again into the mask: how much it covers each pixel
// (its alpha, gathered as 1 - (1 - a)(1 - b); a glow by the light it adds, into g) and the nearest depth, against the scene's
// depth, which it does not change. Kept for draw_masks: a pass of its own for each sheet of a cloud, and the scene's pass begun
// again after it, cost more than the cloud.
void VulkanBackend::shadow_mask_effect(const Setup &setup, Target &rt, const Slice &vertices, std::uint32_t count, const shadow::MaskUse &use, const Setup &shown, bool between) {
    if (failed_ || rt.framebuffer == VK_NULL_HANDLE || vertices.data == nullptr) return;
    // The first shadow of a run can come from here, and making the maps clears them (not inside the scene's pass).
    if (!shadow_tried_) end_pass();
    if (!shadow_setup()) return;
    MaskDraw m;
    m.pipeline = mask_pipeline(setup.pipeline, use.lifted);
    m.texture = descriptor_for(setup.texture, sampler_for(setup.sampler));
    if (m.pipeline == VK_NULL_HANDLE || m.texture == VK_NULL_HANDLE) return;
    m.target = &rt;
    // An in-between picture's is drawn over its flip's, which only the flip's own later pictures read; the other is the next flip's.
    m.frame = between ? flip_.frame : frame_;
    m.between = between;
    m.constants = setup.constants;
    if (shown.soft && soft_mask_ && mask_reads_depth()) m.constants = shown.constants; // softened as it is shown (draw_mask.frag)
    m.constants.alpha[2] = (use.glow ? 2 : 1) | (shown.soft && soft_mask_ && mask_reads_depth() ? 128 : 0); // a glow covers by the light it adds; the rest by its alpha
    m.scissor = setup.scissor;
    std::copy_n(setup.blend_constant, 4, m.blend_constant);
    m.vertices = vertices;
    m.count = count;
    masks_.push_back(m);
}

// The effects kept by shadow_mask_effect, in their order: one pass for all of a picture's.
void VulkanBackend::draw_masks() {
    if (masks_.empty()) return;
    masks_drawn_.clear();
    masks_drawn_.swap(masks_);
    if (failed_) return;
    end_pass();
    gpu_step(kGpuDrawing);
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    const MaskDraw *open = nullptr; // the first of the pass being recorded
    bool usable = false;
    std::uint32_t w = 0, h = 0, by = 1;
    const bool reads = mask_reads_depth();
    const VkPipelineLayout layout = reads ? draw_soft_layout_ : draw_layout_;
    VkPipeline bound{};
    const auto end = [&] {
        if (!usable) return;
        api_.vkCmdEndRenderPass(cmd);
        barrier(cmd);
        usable = false;
    };
    for (const MaskDraw &m : masks_drawn_) {
        if (open == nullptr || open->target != m.target || open->frame != m.frame || open->between != m.between) {
            end();
            open = &m;
            bound = {};
            const VkDescriptorSet depth = reads ? descriptor_for(m.target->depth.view, samplers_[2 | 4]) : VkDescriptorSet{};
            usable = (!reads || depth != VK_NULL_HANDLE) && begin_mask(*m.target, m.frame, m.between);
            if (usable && reads) api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 1, 1, &depth, 0, nullptr);
            by = static_cast<std::uint32_t>(shadow_mask_downs_[m.frame % 2u]);
            w = shadow_masks_[m.frame % 2u].width;
            h = shadow_masks_[m.frame % 2u].height;
        }
        if (!usable) continue;
        if (m.pipeline != bound) {
            api_.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m.pipeline);
            bound = m.pipeline;
        }
        // The mask's pixels whose picture's pixel is in the draw's scissor.
        const auto within = [by](std::int32_t from, std::uint32_t size, std::uint32_t all, std::int32_t &low, std::uint32_t &count) {
            const std::uint32_t first = static_cast<std::uint32_t>(std::max(from, 0));
            const std::uint32_t a = std::min((first + by - 1u) / by, all), b = std::min((first + size + by - 1u) / by, all);
            low = static_cast<std::int32_t>(a);
            count = b - a;
        };
        VkRect2D scissor{};
        within(m.scissor.offset.x, m.scissor.extent.width, w, scissor.offset.x, scissor.extent.width);
        within(m.scissor.offset.y, m.scissor.extent.height, h, scissor.offset.y, scissor.extent.height);
        api_.vkCmdSetScissor(cmd, 0, 1, &scissor);
        api_.vkCmdSetBlendConstants(cmd, m.blend_constant);
        DrawConstants constants = m.constants;
        constants.alpha[2] |= static_cast<std::int32_t>(by) << 8;
        api_.vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof constants, &constants);
        api_.vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &m.texture, 0, nullptr);
        const VkDeviceSize remainder = m.vertices.offset % sizeof(GpuVertex);
        api_.vkCmdBindVertexBuffers(cmd, 0, 1, &m.vertices.buffer, &remainder);
        api_.vkCmdDraw(cmd, m.count, 1, static_cast<std::uint32_t>(m.vertices.offset / sizeof(GpuVertex)), 0);
    }
    end();
    gpu_step(kGpuMask);
}

void VulkanBackend::drop_masks(const Target &rt) {
    std::erase_if(masks_, [&](const MaskDraw &m) { return m.target == &rt; });
}

// Begins the pass into the mask of `frame`, cleared for the picture's first effect. False: there is none, and no pass is open.
bool VulkanBackend::begin_mask(Target &rt, std::uint64_t frame, bool between) {
    const std::uint32_t full_w = rt.width * static_cast<std::uint32_t>(scale_), full_h = rt.height * static_cast<std::uint32_t>(scale_);
    if (rt.framebuffer == VK_NULL_HANDLE || full_w > rt.depth.width || full_h > rt.depth.height) return false;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    const std::size_t k = static_cast<std::size_t>(frame % 2u);
    Image &mask = shadow_masks_[k];
    VkFramebuffer &mask_fb = shadow_mask_fbs_[k];
    VkImageView &mask_depth = shadow_mask_depths_[k];
    std::uint64_t &mask_frame = shadow_mask_frames_[k];
    int &down = shadow_mask_downs_[k];
    // One size for all of a picture's effects.
    if ((between && !between_mask_) || mask_frame != frame) down = mask_down();
    const auto by = static_cast<std::uint32_t>(down);
    const std::uint32_t w = (full_w + by - 1u) / by, h = (full_h + by - 1u) / by;
    if (mask.width != w || mask.height != h) {
        drop_framebuffer(mask_fb);
        discard_image(mask);
        mask_depth = VK_NULL_HANDLE;
        if (!create_image(w, h, shadow_mask_format_, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                          VK_IMAGE_ASPECT_COLOR_BIT, mask)) {
            memory_short_ = true;
            return false;
        }
        initialize_layout(cmd, mask.image, VK_IMAGE_ASPECT_COLOR_BIT);
        barrier(cmd);
    }
    if (between && !between_mask_) mask_frame = ~0ull;
    const bool first = mask_frame != frame; // the first effect of this frame: nothing covered yet
    if (first || mask_depth != rt.depth.view || mask_fb == VK_NULL_HANDLE) {
        drop_framebuffer(mask_fb);
        const VkImageView views[2] = {mask.view, rt.depth.view};
        auto fb = vk::make<VkFramebufferCreateInfo>(VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO);
        fb.renderPass = interpolate_ ? shadow_mask_small_ : shadow_mask_pass_;
        fb.attachmentCount = interpolate_ ? 1u : 2u;
        fb.pAttachments = views;
        fb.width = w;
        fb.height = h;
        fb.layers = 1;
        if (!vk::check(api_.vkCreateFramebuffer(dev_, &fb, nullptr, &mask_fb), "vkCreateFramebuffer (shadow mask)")) {
            mask_fb = VK_NULL_HANDLE;
            return false;
        }
        if (mask_depth != rt.depth.view) mask_frame = 0;
        mask_depth = rt.depth.view;
    }
    auto info = vk::make<VkRenderPassBeginInfo>(VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    VkClearValue nothing{};
    nothing.color = {{0.0f, 0.0f, 0.0f, 1.0f}}; // nothing covered, as far as can be
    const bool fresh = mask_frame != frame;
    info.renderPass = interpolate_ ? (fresh ? shadow_mask_small_first_ : shadow_mask_small_) : fresh ? shadow_mask_first_ : shadow_mask_pass_;
    info.framebuffer = mask_fb;
    info.renderArea = {{0, 0}, {w, h}};
    info.clearValueCount = fresh ? 1u : 0u;
    info.pClearValues = &nothing;
    api_.vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    mask_frame = frame;
    if (between) between_mask_ = true;
    // The middle of each pixel is that of the picture's pixel shadow_soft.frag wants there: the first of `down`.
    const float size = 1.0f / static_cast<float>(down), at = 0.5f - 0.5f * size;
    const VkViewport viewport{at, at, static_cast<float>(rt.color.width) * size, static_cast<float>(rt.color.height) * size, 0.0f, 1.0f};
    api_.vkCmdSetViewport(cmd, 0, 1, &viewport);
    return true;
}

// The in-game menu's background, made from `picture` (its part up to uv_max, shown at `aspect`) for a view of `window`'s
// size: the picture cropped to the view's shape (not stretched) and shrunk, blurred horizontally and vertically three
// times, wider each time, and darkened, as the OpenGL renderer does it. Shown stretched over the whole view. nullptr when it
// cannot be made (the picture is shown as it is then).
const VulkanBackend::Image *VulkanBackend::blur(const Image &picture, float uv_max_x, float uv_max_y, float aspect, VkExtent2D window) {
    if (blur_failed_ || failed_ || window.width == 0 || window.height == 0 || aspect <= 0.0f) return nullptr;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    if (blur_pipeline_ == VK_NULL_HANDLE) {
        const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (ensure_post()) {
            blur_pipeline_ = make_post_pipeline(shader_module(vk::kBlurVertSpirv, sizeof vk::kBlurVertSpirv),
                                                shader_module(vk::kBlurFragSpirv, sizeof vk::kBlurFragSpirv), post_pass_);
        }
        bool made = blur_pipeline_ != VK_NULL_HANDLE;
        for (int i = 0; made && i < 2; ++i) {
            made = create_image(kBlurW, kBlurH, kColorFormat, usage, VK_IMAGE_ASPECT_COLOR_BIT, blur_[i]) &&
                   make_post_framebuffer(blur_[i], blur_fb_[i]);
            if (made) initialize_layout(cmd, blur_[i].image, VK_IMAGE_ASPECT_COLOR_BIT);
        }
        if (!made) {
            std::fprintf(stderr, "[vulkan] the menu's blurred background cannot be made: the picture is shown as it is\n");
            blur_failed_ = true;
            return nullptr;
        }
    }
    const VkSampler linear = samplers_[1 | 2 | 4];
    const VkDescriptorSet sets[3] = {descriptor_for(picture.view, linear), descriptor_for(blur_[0].view, linear),
                                     descriptor_for(blur_[1].view, linear)};
    for (const VkDescriptorSet set : sets) {
        if (set == VK_NULL_HANDLE) return nullptr;
    }
    barrier(cmd); // the last picture shown from them is done
    // The picture's part the view's shape covers: wider than the picture, its top and bottom are cropped; taller, its sides.
    const float shape = static_cast<float>(window.width) / static_cast<float>(window.height);
    float off_x = 0.0f, off_y = 0.0f, scale_x = 1.0f, scale_y = 1.0f;
    if (shape > aspect) {
        scale_y = aspect / shape;
        off_y = (1.0f - scale_y) * 0.5f;
    } else {
        scale_x = shape / aspect;
        off_x = (1.0f - scale_x) * 0.5f;
    }
    const VkExtent2D area{kBlurW, kBlurH};
    const PostConstants shrink{{off_x * uv_max_x, off_y * uv_max_y, scale_x * uv_max_x, scale_y * uv_max_y, 0.0f, 0.0f, 1.0f, 0.0f}};
    post_draw(post_pass_, blur_fb_[0], area, blur_pipeline_, &sets[0], 1, shrink);
    const float widths[3] = {1.0f, 2.0f, 4.0f};
    int from = 0;
    for (const float width : widths) {
        for (int vertical = 0; vertical < 2; ++vertical) {
            const bool last = width == widths[2] && vertical == 1;
            const PostConstants pass{{0.0f, 0.0f, 1.0f, 1.0f, vertical != 0 ? 0.0f : width / static_cast<float>(kBlurW),
                                      vertical != 0 ? width / static_cast<float>(kBlurH) : 0.0f, last ? 0.55f : 1.0f, 0.0f}};
            post_draw(post_pass_, blur_fb_[1 - from], area, blur_pipeline_, &sets[1 + from], 1, pass);
            from = 1 - from;
        }
    }
    return &blur_[from]; // blur_[0], after an even number of passes
}

// What is shown beside `picture` (its part up to uv_max, shown at `aspect`) in a view of `window`'s size that it does not
// fill: its own outermost pixels run on outward, softer and darker with the distance (vk_shaders/sides.frag), the whole view
// with the picture's place in it left black. Made for every picture shown, from that picture, so that a fade is one fade;
// small, it is only ever soft. nullptr when the picture fills the view (but for a hair), or when it cannot be made.
const VulkanBackend::Image *VulkanBackend::sides(const Image &picture, float uv_max_x, float uv_max_y, float aspect, VkExtent2D window) {
    if (!sides_on_ || sides_failed_ || failed_ || window.width == 0 || window.height == 0 || aspect <= 0.0f) return nullptr;
    const float shape = static_cast<float>(window.width) / static_cast<float>(window.height);
    const bool upright = shape < aspect; // above and below it
    const float share = upright ? shape / aspect : aspect / shape;
    if (share > 0.98f) return nullptr;
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    if (sides_pipeline_ == VK_NULL_HANDLE) {
        const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (ensure_post()) {
            sides_pipeline_ = make_post_pipeline(shader_module(vk::kBlurVertSpirv, sizeof vk::kBlurVertSpirv),
                                                 shader_module(vk::kSidesFragSpirv, sizeof vk::kSidesFragSpirv), post_pass_);
        }
        const auto make = [&](std::uint32_t w, std::uint32_t h, Image &image, VkFramebuffer &fb) {
            if (!create_image(w, h, kColorFormat, usage, VK_IMAGE_ASPECT_COLOR_BIT, image) || !make_post_framebuffer(image, fb)) return false;
            initialize_layout(cmd, image.image, VK_IMAGE_ASPECT_COLOR_BIT);
            return true;
        };
        if (sides_pipeline_ == VK_NULL_HANDLE || !make(kStripW, kStripH, strip_, strip_fb_) ||
            !make(kSidesW, kSidesH, sides_[0], sides_fb_[0]) || !make(kSidesW, kSidesH, sides_[1], sides_fb_[1])) {
            std::fprintf(stderr, "[vulkan] what is beside a picture cannot be made: it stays black\n");
            sides_failed_ = true;
            return nullptr;
        }
    }
    const int next = 1 - sides_at_;
    const VkSampler linear = samplers_[1 | 2 | 4];
    const VkDescriptorSet last = descriptor_for(sides_[sides_at_].view, linear);
    const VkDescriptorSet from_picture[2] = {descriptor_for(picture.view, linear), last};
    const VkDescriptorSet from_strip[2] = {descriptor_for(strip_.view, linear), last};
    if (last == VK_NULL_HANDLE || from_picture[0] == VK_NULL_HANDLE || from_strip[0] == VK_NULL_HANDLE) return nullptr;
    // A moving picture's edge flickers: the sides follow it within about a tenth of a second, the shader sees to it that they
    // are never far from it. At once when there were none a picture ago.
    const auto now = Clock::now();
    const bool follows = sides_shown_ + 1 == shown_ && sides_shape_ == shape;
    const float follow = follows ? 1.0f - std::exp(-std::chrono::duration<float>(now - sides_time_).count() / 0.1f) : 1.0f;
    sides_shown_ = shown_;
    sides_shape_ = shape;
    sides_time_ = now;
    barrier(cmd); // the last picture shown from them is done
    const float turned = upright ? 1.0f : 0.0f;
    post_draw(post_pass_, strip_fb_, {kStripW, kStripH}, sides_pipeline_, from_picture, 2, {{0.0f, 0.0f, uv_max_x, uv_max_y, 0.0f, turned, 1.0f, 0.0f}});
    post_draw(post_pass_, sides_fb_[next], {kSidesW, kSidesH}, sides_pipeline_, from_strip, 2, {{0.0f, 0.0f, 1.0f, 1.0f, share, turned, follow, 0.0f}});
    sides_at_ = next;
    return &sides_[next];
}

// ---------------------------------------------------------------- frame interpolation

// The value of a state register as it was when `key` was captured.
std::uint32_t key_reg(const DrawKey &key, std::uint32_t reg) {
    for (std::size_t i = 0; i < kStateRegs.size(); ++i) {
        if (kStateRegs[i] == reg) return key[i];
    }
    return 0;
}

// Effects only (the game's layers for them; without layers, what writes no depth), blended so that nothing of them is left
// once their colours or their alpha are 0.
void VulkanBackend::tell_fade(const TapeEntry &entry, interpolation::BatchView &view) {
    using Fade = interpolation::BatchView::Fade;
    const Setup &s = entry.setup;
    const PipelineKey &p = s.pipeline;
    if (p.blend == 0 || s.clear || s.skinned || !s.moving || s.widen != 1.0f || s.fire.kind != fire::Kind::None) return;
    if (s.layer != gpu::DrawInfo::kNoLayer ? s.layer < 6u : p.depth_write != 0) return;
    if (p.op != 0 && p.op != 2) return; // added, or taken away from what is there
    const std::int32_t func = s.constants.tex[1];
    const bool fog = s.constants.misc[1] != 0;
    if (p.dst == VK_BLEND_FACTOR_ONE && (!s.textured || func == 0) && !fog) {
        view.fade = Fade::Colour;
    } else if (p.src == VK_BLEND_FACTOR_SRC_ALPHA && (p.dst == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA || p.dst == VK_BLEND_FACTOR_ONE) &&
               !(s.textured && func == 3)) { // a texture that replaces the colour has its own alpha
        view.fade = Fade::Alpha;
    } else {
        return;
    }
    std::uint64_t hash = 1469598103934665603ull;
    const auto mix = [&hash](std::uint64_t v) { hash = (hash ^ v) * 1099511628211ull, hash ^= hash >> 32u; };
    for (std::size_t i = 0; i < s.key.size(); ++i) {
        // Not the draw buffer, which alternates, nor the count of palette loads (see same_batch).
        if (i == kStateRegs.size() || (i < kStateRegs.size() && kStateRegs[i] == kFramebufPtr)) continue;
        mix(s.key[i]);
    }
    mix(std::hash<VkImageView>{}(s.texture));
    for (const float f : s.constants.uv_xform) mix(std::bit_cast<std::uint32_t>(f));
    mix(s.layer);
    view.state = hash;
}

// The camera of the vertices being drawn (an index into cameras_).
std::uint16_t VulkanBackend::camera_for(const gpu::Ge &ge) {
    if (camera_ != kNoCamera && camera_generation_ == ge.camera_generation()) return camera_; // nothing was written
    camera_generation_ = ge.camera_generation();
    Camera c;
    std::copy(ge.view_matrix().m.begin(), ge.view_matrix().m.end(), c.view.begin());
    std::copy(ge.proj_matrix().m.begin(), ge.proj_matrix().m.end(), c.proj.begin());
    c.viewport = {gpu::float24(ge.reg(kViewportXScale)), gpu::float24(ge.reg(kViewportYScale)),
                  gpu::float24(ge.reg(kViewportZScale)), gpu::float24(ge.reg(kViewportXCenter)),
                  gpu::float24(ge.reg(kViewportYCenter)), gpu::float24(ge.reg(kViewportZCenter)),
                  static_cast<float>(ge.reg(kOffsetX) & 0xFFFFu) / 16.0f,
                  static_cast<float>(ge.reg(kOffsetY) & 0xFFFFu) / 16.0f};
    const std::uint16_t found = interpolation::camera_index(cameras_, c, camera_);
    if (found != kNoCamera) camera_ = found;
    return found;
}

// A copy of a picture shown, for the in-between pictures of the next flip to start from.
void VulkanBackend::ensure_slot(Image &slot, std::uint32_t w, std::uint32_t h) {
    if (slot.image != VK_NULL_HANDLE && slot.width == w && slot.height == h) return;
    discard_image(slot);
    if (create_image(w, h, kColorFormat, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, slot)) {
        initialize_layout(frames_[static_cast<std::size_t>(current_frame_)].main, slot.image, VK_IMAGE_ASPECT_COLOR_BIT);
    } else {
        memory_short_ = true;
    }
    previous_valid_ = false; // the older picture, if it was this slot, is gone
}

// Schedules the in-between pictures, the first one due at once, ending with the flip's own picture. Returns false
// (nothing scheduled) when this flip cannot be interpolated; the caller then shows it as usual. Either way the picture
// is kept for the next flip.
bool VulkanBackend::present_interpolated(Target &shown, const float uv_max[2]) {
    const TimedScope timed_step(step_times_, kFlip);
    const auto now = Clock::now();
    const auto interval = now - last_flip_;
    last_flip_ = now;

    ensure_slot(slots_[0], shown.color.width, shown.color.height);
    ensure_slot(slots_[1], shown.color.width, shown.color.height);
    if (slots_[0].image == VK_NULL_HANDLE || slots_[1].image == VK_NULL_HANDLE) return false;

    finish_flip_work();
    replay_.match_begin(shown.address);

    // The batches that drew to the picture being shown, and whether anything else wrote to it.
    std::vector<TapeEntry> &mine = mine_;
    mine.clear();
    bool self_sampled = false;
    for (TapeEntry &e : tape_) {
        if (e.setup.target_address != shown.address) continue;
        self_sampled = self_sampled || e.setup.self_sampled;
        mine.push_back(std::move(e));
    }
    const bool copied = touched_.count(shown.address) != 0 || touched_.count(~0u) != 0;

    // Keep this picture for the next flip.
    end_pass();
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = copy.srcSubresource;
    copy.extent = {shown.color.width, shown.color.height, 1};
    barrier(cmd); // the last picture shown from the slot is done
    api_.vkCmdCopyImage(cmd, shown.color.image, VK_IMAGE_LAYOUT_GENERAL, slots_[fill_slot_].image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    barrier(cmd);

    // 2D batches: the same on-screen thing in two flips has the same draw state (texture, blending...; the game
    // alternates two draw buffers, so which one it went to does not count), the same texture (a texture whose content
    // changed is another image, see texture_for) and the same number of vertices.
    const auto same_batch = [](const TapeEntry &a, const TapeEntry &b) {
        if (a.vertices.size() != b.vertices.size() || a.setup.through != b.setup.through || a.setup.texture != b.setup.texture) return false;
        for (std::size_t i = 0; i < a.setup.key.size(); ++i) {
            if (i < kStateRegs.size() && kStateRegs[i] == kFramebufPtr) continue; // the draw buffer alternates every flip
            // Nor the count of palette loads: the game loads them again every flip (text, name tags, icons), so it never
            // matched and such 2D stood still between flips, then jumped. A palette of other colors is another texture.
            if (i == kStateRegs.size()) continue;
            if (a.setup.key[i] != b.setup.key[i]) return false;
        }
        for (int i = 0; i < 4; ++i) {
            if (a.setup.constants.uv_xform[i] != b.setup.constants.uv_xform[i]) return false;
        }
        return true;
    };
    const auto counted = [](const TapeEntry &e) { return e.setup.constants.misc[0] == 0 && e.setup.textured; };
    const auto clears_screen = [](const std::vector<TapeEntry> &batches) {
        for (const TapeEntry &e : batches) {
            const std::uint32_t mode = key_reg(e.setup.key, kClearMode);
            if ((mode & 1u) != 0 && (mode & 0x100u) != 0) return true; // clear mode with the color buffer
        }
        return false;
    };
    // Pictures that come slowly (MHF_VK_DUMP_EVEN) do not make the flips' gaps too long to blend.
    const auto ms = even_pictures_ ? 1000.0 / 30.0 : std::chrono::duration<double, std::milli>(interval).count();
    if (interval >= std::chrono::milliseconds(200)) long_gap_ = true; // such a flip gets no in-between pictures: tell_load comes later
    bool done = false;
    std::vector<int> partner;
    const PacingEvent decision = interpolation::classify_flip(previous_valid_, copied || self_sampled, ms, mine.empty() || previous_.empty(), [&] {
        return interpolation::analyze_2d(mine, previous_, partner, same_batch, counted) > interpolation::kMaxChangedSprites &&
               !clears_screen(mine);
    });
    ++pacing_totals_[decision];
    if (decision == PacingEvent::Scheduled) {
        flip_.partner = std::move(partner);
        spare_.give_back(flip_.before);
        flip_.before.swap(previous_);
        flip_.cameras = cameras_;
        flip_.cameras_before.clear();
        for (const Camera &c : cameras_) {
            const Camera *before = interpolation::continued_camera(c, previous_cameras_);
            flip_.cameras_before.push_back(before != nullptr ? *before : c);
        }
        // Where each point of this flip was in the previous one (objects that move on their own).
        std::size_t points = 0;
        for (const TapeEntry &e : flip_.before) points += e.origins.size() * 2;
        point_history_.reset(points);
        for (const TapeEntry &e : flip_.before) point_history_.add(e.origins);
        for (TapeEntry &e : mine) {
            point_history_.recall(e.origins);
            // Effects: blended and not writing depth (particles such as dust and smoke, but also layers such as the snow
            // over the terrain).
            const bool effect = (key_reg(e.setup.key, kAlphaBlendEnable) & 1u) != 0 && (key_reg(e.setup.key, kZWriteDisable) & 1u) != 0;
            if (effect) interpolation::unpair_jumping_particles(e.origins);
        }
        flip_.address = shown.address;
        flip_.width = shown.width;
        flip_.height = shown.height;
        flip_.stride = shown.stride;
        flip_.format = shown.format;
        flip_.before_slot = 1 - fill_slot_;
        flip_.final_slot = fill_slot_;
        flip_.uv_max[0] = uv_max[0];
        flip_.uv_max[1] = uv_max[1];
        flip_.aspect = picture_aspect_;
        flip_.shadow_before = flip_.shadow;
        flip_.frame = frame_;
        flip_.fire_view = fire_view_;
        flip_.glowing = shown.glowing;
        flip_.shadow = shadow_->pass();
        flip_.shadow.valid = flip_.shadow.valid && shadow_->done_frame() == frame_ && flip_.shadow.address == shown.address;
        ++between_flip_; // its in-between pictures check each batch for the shadows once, the first time
        // As many pictures as the drawing thread can make without holding up the game's next display list: what the
        // lists and the rest leave of the flip, with a margin, and at most three quarters of it.
        if (afforded_ <= 1) between_ms_ *= 0.95; // none made, none measured: try again now and then
        // Never more than the game's own pace: with the gap as measured, pictures that slowed the game down looked
        // affordable for that (a longer gap has more room), and it stayed slow (the village with the shadows: 24 a second).
        const double interval_ms = std::min(std::chrono::duration<double, std::milli>(interval).count(), 1000.0 / 29.97);
        const std::uint64_t cpu = thread_cpu_ns();
        if (flip_cpu_ns_ != 0 && interval_ms < 100.0) {
            const double other = std::max(0.0, static_cast<double>(cpu - flip_cpu_ns_) / 1e6 - between_spent_ms_);
            other_ms_ = other_ms_ <= 0.0 ? other : other_ms_ * 0.8 + other * 0.2;
        }
        flip_cpu_ns_ = cpu;
        between_spent_ms_ = 0;
        const double budget = std::clamp((0.92 * interval_ms - other_ms_) / std::max(interval_ms, 1.0), 0.0, 0.75);
        afforded_ = interpolation::affordable_factor(factor_, afforded_, between_ms_, interval_ms, budget);
        // Pictures left out count only where the display shows each at its moment; elsewhere the next one takes their slot.
        const bool all_made = vk::present_late_hook == nullptr || pictures_made_ >= planned_pictures_;
        // Two players' shadows give way before the pictures do.
        const double gap_ms = std::chrono::duration<double, std::milli>(interval).count();
        tell_load(afforded_, shown.color.width * shown.color.height);
        afforded_ = late_flips_.limit(gap_ms, afforded_, all_made, [&] { return load_on_ && c_->shadow_load.late(); });
        shadow_half_ = load_on_ && c_->shadow_load.half();
        planned_pictures_ = afforded_;
        pictures_made_ = 0;
        if (even_pictures_) afforded_ = factor_;
        even_step_ = 0;
        flipped_at_ = now;
        pacing_.begin(now, interval, afforded_); // the first in-between picture goes out at once
        done = true;
    }
    spare_.give_back(previous_);
    previous_.swap(mine);
    if (done) flip_.now = &previous_; // the pictures of this flip draw from it, and the next flip pairs against it
    previous_cameras_ = cameras_;
    previous_valid_ = !copied && !self_sampled && !previous_.empty();
    fill_slot_ = 1 - fill_slot_;
    // The matching, and the second design's work once a flip when pictures come, on a helper: it reads only the
    // flip's draws and the batches of this flip and the one before, which stay as they are until the next flip.
    const bool prepare = done && afforded_ > 1 && replay_.enabled;
    replay_.tasks().post(flip_work_, [this, prepare, label = shown_ + 1] {
        replay_.flip_label = label;
        replay_.match_end();
        if (prepare && replay_.ready && !replay_.summaries_before.empty()) {
            replay_.prepare(interpolation::views_of(*flip_.now, tell_fade), interpolation::views_of(flip_.before, tell_fade));
        }
    });

    interpolation_log_.flip(afforded_, pacing_totals_, shown_, now, cost_);
    return done;
}

// This view's shadows are no longer ShadowLoad's: at full size from the next flip on.
void VulkanBackend::leave_load() {
    if (load_on_) c_->shadow_load.leave(this);
    load_on_ = shadow_half_ = false;
}

// Tells ShadowLoad of this view at a flip that gets in-between pictures: those the drawing thread can make of it.
void VulkanBackend::tell_load(int pictures, std::uint32_t pixels) {
    const bool on = timestamps_ != VK_NULL_HANDLE && shadow_down_asked() <= 0 && shadows_whole() && scale_ >= 2 &&
                    live_->shadow.load(std::memory_order_relaxed);
    if (!on) {
        leave_load();
        return;
    }
    load_on_ = true;
    c_->shadow_load.view(this, 29.97 * pictures, pixels, vk::present_late_hook != nullptr, late_flips_.holding());
    // A zone was loading, or a menu covered the game: no shadows for some flips. How they look now is new to the player.
    if (shadow_->done_frame() == frame_) {
        if (long_gap_ || frame_ > shaded_frame_ + 3) c_->shadow_load.pause(this);
        long_gap_ = false;
        shaded_frame_ = frame_;
    }
    // Pictures left out before the shadows gave way: they come back.
    if (!shadow_half_ && c_->shadow_load.half()) late_flips_.give_back();
}

// Whether the first batch clears the colour of all `width` x `height` pixels shown: nothing from before is left then. The game
// clears with rectangles beside each other, each two triangles.
bool VulkanBackend::clears_all(const std::vector<TapeEntry> &batches, std::uint32_t width, std::uint32_t height) {
    const auto first = std::find_if(batches.begin(), batches.end(), [](const TapeEntry &e) { return !e.vertices.empty(); });
    bool all = false;
    if (first != batches.end() && first->setup.through && first->setup.widen == 1.0f) {
        const Setup &s = first->setup;
        const std::uint32_t mode = key_reg(s.key, kClearMode);
        const std::uint32_t *box = s.scissor_box;
        if ((mode & 1u) != 0 && (mode & 0x300u) == 0x300u && box[0] == 0 && box[1] == 0 && box[2] + 1u >= width && box[3] + 1u >= height) {
            const float w = static_cast<float>(width), h = static_cast<float>(height);
            double area = 0.0;
            float reach = 0.0f; // the rectangles so far cover the picture's height from the left edge to here, without a gap
            const std::vector<GpuVertex> &v = first->vertices;
            for (std::size_t i = 0; i + 6 <= v.size(); i += 6) {
                float x0 = v[i].x, x1 = x0, y0 = v[i].y, y1 = y0;
                area = 0.0;
                for (std::size_t k = i; k < i + 6; ++k) {
                    x0 = std::min(x0, v[k].x), x1 = std::max(x1, v[k].x);
                    y0 = std::min(y0, v[k].y), y1 = std::max(y1, v[k].y);
                }
                for (std::size_t k = i; k < i + 6; k += 3) {
                    area += 0.5 * std::abs(static_cast<double>(v[k + 1].x - v[k].x) * (v[k + 2].y - v[k].y) -
                                           static_cast<double>(v[k + 2].x - v[k].x) * (v[k + 1].y - v[k].y));
                }
                if (area + 0.5 < static_cast<double>(x1 - x0) * (y1 - y0)) break; // not a rectangle
                if (y0 <= 0.0f && y1 >= h && x0 <= reach) reach = std::max(reach, x1);
            }
            all = reach >= w;
        }
    }
    static const bool told = std::getenv("MHF_VK_GPU_STEPS") != nullptr;
    if (told && all != clears_all_) {
        std::fprintf(stderr, "[vulkan] in-between pictures start %s\n", all ? (key_reg(first->setup.key, kClearMode) & 0x400u) != 0 ? "empty: the game clears them, the depth too" : "empty: the game clears their colour" : "from the flip before");
    }
    clears_all_ = all;
    clears_depth_ = all && (key_reg(first->setup.key, kClearMode) & 0x400u) != 0;
    return all;
}

// Draws the picture at phase `t` between the previous flip (0) and the one being shown (1) into scratch_: the previous
// picture, then the flip's batches again, 3D moved to that moment (the second design, or the first for what it cannot
// make again) and 2D slid between its two places. False when there is no memory for it.
bool VulkanBackend::render_between(float t) {
    const TimedScope timed_step(step_times_, kBetween);
    struct Timed {
        double &average;
        Clock::time_point start = Clock::now();
        ~Timed() {
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            average = average <= 0.0 ? ms : average * 0.8 + ms * 0.2;
        }
    } timed{between_ms_};
    const std::vector<TapeEntry> &now = *flip_.now;
    const std::vector<TapeEntry> &before_batches = flip_.before;
    end_pass(); // the game's batch being gathered stays open (see show)
    draw_masks();
    gpu_step(kGpuDrawing);
    const Image &before_slot = slots_[flip_.before_slot];
    if (scratch_.framebuffer == VK_NULL_HANDLE || scratch_.width != flip_.width || scratch_.color.width != before_slot.width ||
        scratch_.color.height != before_slot.height) {
        destroy_target(scratch_);
        scratch_ = Target{};
        scratch_.address = flip_.address;
        scratch_.stride = flip_.stride;
        scratch_.width = flip_.width;
        scratch_.format = flip_.format;
        if (!allocate_target(scratch_, flip_.height)) {
            memory_short_ = true;
            return false;
        }
    }
    drop_glow(scratch_);
    // Start from the previous picture (unless the game clears all that is shown first), with a fresh depth buffer.
    VkCommandBuffer cmd = frames_[static_cast<std::size_t>(current_frame_)].main;
    barrier(cmd); // the last picture shown from the scratch target is done
    VkImageCopy copy{};
    copy.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.dstSubresource = copy.srcSubresource;
    copy.extent = {std::min(before_slot.width, scratch_.color.width), std::min(before_slot.height, scratch_.color.height), 1};
    if (!clears_all(now, std::min(flip_.width, 480u), std::min(flip_.height, 272u))) {
        api_.vkCmdCopyImage(cmd, before_slot.image, VK_IMAGE_LAYOUT_GENERAL, scratch_.color.image, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    }
    const VkClearDepthStencilValue far{1.0f, 0};
    const VkImageSubresourceRange depth_range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (!clears_all_ || !clears_depth_) api_.vkCmdClearDepthStencilImage(cmd, scratch_.depth.image, VK_IMAGE_LAYOUT_GENERAL, &far, 1, &depth_range);
    barrier(cmd);
    gpu_step(kGpuStart);

    std::vector<Camera> cameras(flip_.cameras.size());
    for (std::size_t i = 0; i < cameras.size(); ++i) cameras[i] = interpolation::between(flip_.cameras_before[i], flip_.cameras[i], t);
    const auto us = [](Clock::time_point from, Clock::time_point to) {
        return std::chrono::duration<double, std::micro>(to - from).count();
    };
    // All the vertices of the picture first (one upload), then the batches draw from ranges of them.
    const auto t_calc = Clock::now();
    // The second design: the 3D batches are made again from their triangles before clipping, moved with their draw's
    // transforms blended to this moment, then clipped and placed as the GE does.
    const bool v2 = replay_.enabled && replay_.ready && !replay_.summaries_before.empty();
    if (!v2 && !replay_.summaries_before.empty() && !replay_.older.empty()) { // (a loading screen has nothing to blend)
        ++run_figures_.unblended;
        ++run_figures_.action_unblended;
    }
    interpolation::Matrix camera_at{};    // the camera's motion up to this moment, for the shadows
    interpolation::Matrix scene_motion{}; // how the scenery itself moved, from the flip to this moment
    interpolation::Matrix scene_whole{};  // and over the whole flip, from the one before
    interpolation::Matrix scene_projection{}; // the projection the scenery is drawn with at this moment (a zoom blends it)
    bool scene_moved = false;
    // The flip's shadows hold while at most one newer map was drawn (there are two).
    const bool shadows_on = live_->shadow.load(std::memory_order_relaxed);
    bool shadow_pending = flip_.shadow.valid && shadow_ready_ && shadows_on && shadow_->generation() - flip_.shadow.generation < 2u;
    if (v2) {
        if (!replay_.prepared) replay_.prepare(interpolation::views_of(now, tell_fade), interpolation::views_of(before_batches, tell_fade));
        gpu::FlipTrace::get().mark("prepared");
        camera_at = replay_.place_at(t);
        if (shadow_pending) scene_moved = replay_.scene_motion(t, scene_motion, scene_whole, &scene_projection);
        cost_.replay_us += us(t_calc, Clock::now());
        gpu::FlipTrace::get().mark("moved");
    }
    // Where each batch's vertices go in the picture's upload. The 3D batches made again are copied there straight from
    // the chunks they were placed into; the others are worked on in staging_ first (2D slid, the first design's 3D
    // placed again), then copied.
    const auto made_again = [&](const TapeEntry &entry) { return v2 && !entry.setup.through && entry.raw_complete; };
    staging_.clear();
    ranges_.assign(now.size(), Range{});
    std::size_t total = 0;
    for (std::size_t i = 0; i < now.size(); ++i) {
        const TapeEntry &entry = now[i];
        if (made_again(entry)) {
            std::size_t count = 0;
            for (std::size_t k = replay_.first_chunk[i]; k < replay_.chunks.size() && replay_.chunks[k].batch == i; ++k) {
                count += replay_.placed(k).size();
            }
            ranges_[i] = Range{total, count, 0};
            total += count;
            continue;
        }
        ranges_[i] = Range{total, entry.vertices.size(), staging_.size()};
        total += entry.vertices.size();
        staging_.insert(staging_.end(), entry.vertices.begin(), entry.vertices.end());
    }
    // Placing the vertices again reads shared data only and writes disjoint ranges of the staging buffer, so big
    // pictures are split between a few threads (the drawing thread takes the first share).
    const auto place_batches = [&](std::size_t from, std::size_t to) {
        for (std::size_t i = from; i < to; ++i) {
            const TapeEntry &entry = now[i];
            if (made_again(entry)) continue;
            const std::span<GpuVertex> vertices(staging_.data() + ranges_[i].staged, ranges_[i].count);
            if (entry.setup.through) {
                const int partner = i < flip_.partner.size() ? flip_.partner[i] : -1;
                if (partner >= 0 && entry.setup.constants.misc[0] == 0) {
                    interpolation::blend_vertices(before_batches[static_cast<std::size_t>(partner)].vertices, vertices, t);
                }
            } else {
                interpolation::place_again(entry.origins, cameras, vertices, t);
            }
        }
    };
    // Big pictures are shared out between a few threads, a few batches at a time.
    if (staging_.size() >= 12000) interpolation::in_shares(replay_.tasks(), now.size(), 4, place_batches);
    else place_batches(0, now.size());
    const auto t_upload = Clock::now();
    const VkDeviceSize bytes = total * sizeof(GpuVertex);
    const Slice slice = bytes != 0 ? allocate(bytes, sizeof(GpuVertex)) : Slice{};
    if (slice.data != nullptr) {
        auto *out = reinterpret_cast<GpuVertex *>(slice.data);
        for (std::size_t i = 0; i < now.size(); ++i) {
            GpuVertex *to = out + ranges_[i].first;
            float over = lens_fade(now[i].setup, now[i].vertices);
            if (!made_again(now[i])) {
                if (ranges_[i].count != 0) std::memcpy(to, staging_.data() + ranges_[i].staged, ranges_[i].count * sizeof(GpuVertex));
                if (over > 0.0f) fade_at_lens(std::span<const GpuVertex>(staging_.data() + ranges_[i].staged, ranges_[i].count), to, over);
                continue;
            }
            for (std::size_t k = replay_.first_chunk[i]; k < replay_.chunks.size() && replay_.chunks[k].batch == i; ++k) {
                const std::span<const GpuVertex> placed = replay_.placed(k);
                if (!placed.empty()) std::memcpy(to, placed.data(), placed.size_bytes());
                if (now[i].vertices.empty()) over = lens_fade(now[i].setup, placed); // the flip cut all of it away
                if (over > 0.0f) fade_at_lens(placed, to, over);
                to += placed.size();
            }
        }
    }
    if (slice.data != nullptr) { // weather overlays of a wider picture, widened as when the flip drew them
        auto *out = reinterpret_cast<GpuVertex *>(slice.data);
        for (std::size_t i = 0; i < now.size(); ++i) {
            lead_fire(now[i].setup.fire, t, out + ranges_[i].first, ranges_[i].count);
            if (now[i].setup.widen != 1.0f) HudLayout::widen(std::span<GpuVertex>(out + ranges_[i].first, ranges_[i].count), now[i].setup.widen);
        }
    }
    gpu::FlipTrace::get().mark("uploaded");
    const auto t_state = Clock::now();
    cost_.calc_us += us(t_calc, t_upload);
    cost_.upload_us += us(t_upload, t_state);
    // SMAA as in the flip's own picture: after the 3D, before the 2D over it (or at the end, when none follows).
    bool smaa_pending = live_->smaa.load(std::memory_order_relaxed) && screen_sized(scratch_);
    bool smaa_scene = false;
    flames_.clear();
    // Projected shadows, as in the flip's own picture: once, after the 3D scene and before the 2D drawing over it.
    bool shadow_scene = false;
    between_mask_ = false;
    if (between_checks_flip_ != between_flip_ || between_checks_.size() != now.size()) {
        between_checks_.assign(now.size(), 0);
        between_checks_flip_ = between_flip_;
    }
    if (slice.data != nullptr) {
        for (std::size_t i = 0; i < now.size(); ++i) {
            if (ranges_[i].count == 0) continue;
            Slice part = slice;
            part.offset += ranges_[i].first * sizeof(GpuVertex);
            part.data += ranges_[i].first * sizeof(GpuVertex);
            // What the shadows' rules look at: the batch as the flip drew it (the upload is not read back: it may be slow memory).
            const std::span<const GpuVertex> vertices(now[i].vertices);
            if (shadow_pending && (key_reg(now[i].setup.key, kClearMode) & 1u) == 0) {
                const bool haze = shadow_->is_haze(shadow_batch(now[i].setup), vertices);
                if (!now[i].setup.through && !haze) {
                    if ((key_reg(now[i].setup.key, kZTestEnable) & 1u) != 0 && (key_reg(now[i].setup.key, kZWriteDisable) & 1u) == 0) {
                        shadow_scene = true;
                    }
                } else if (shadow_scene) {
                    shadow_pending = false;
                    // A fixed point has the eye coordinates v_t = C * v_flip, with C = (the camera's motion up to t) * (its
                    // motion over the whole flip, undone): the pixel looks up the map through v_flip = C^-1 * v_t.
                    float eye_to_map[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
                    const bool moved = v2 && (scene_moved || replay_.camera_motion.valid);
                    if (moved) {
                        const interpolation::Matrix c =
                            scene_moved ? scene_motion : interpolation::multiply(camera_at, replay_.camera_motion.inverse);
                        for (int k = 0; k < 3; ++k) {
                            for (int j = 0; j < 3; ++j) eye_to_map[3 * k + j] = c[static_cast<std::size_t>(4 * k + j)];
                            eye_to_map[9 + k] = c[static_cast<std::size_t>(12 + k)];
                        }
                    }
                    // The player and the characters with a small map move between flips: it is drawn again with them where they are at this moment, from
                    // the same points of the flip before, by the same motion as the rest of the shadows.
                    if (moved && (flip_.shadow.player_half > 0.0f || std::ranges::any_of(flip_.shadow.fields, [](const shadow::Pass::Field &f) { return f.half > 0.0f; }))) {
                        const interpolation::Matrix motion =
                            scene_moved ? scene_whole : interpolation::rigid_at(replay_.camera_motion, 1.0f);
                        shadow::MapGeometry between;
                        if (shadow_->player_between(flip_.shadow, motion, t, between)) draw_small_maps(flip_.shadow, between);
                    }
                    // A camera that zooms changes its projection: each pixel's point is found with the one it was drawn with.
                    const auto &q = scene_projection;
                    const float proj_t[6] = {q[0], q[5], q[10], q[11], q[14], q[15]};
                    // The flip before's map, while it is still kept (kMaps), through the motion of the whole flip too.
                    const shadow::Pass &before = flip_.shadow_before;
                    float older_eye_to_map[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
                    const bool older = before.valid && shadow_->generation() - before.generation < static_cast<std::uint64_t>(shadow::kMaps) &&
                                       before.generation + 1u == flip_.shadow.generation;
                    if (older && moved) {
                        const interpolation::Matrix whole = scene_moved ? scene_whole : interpolation::rigid_at(replay_.camera_motion, 1.0f);
                        const interpolation::Matrix c =
                            interpolation::multiply(scene_moved ? scene_motion : interpolation::multiply(camera_at, replay_.camera_motion.inverse), whole);
                        for (int k = 0; k < 3; ++k) {
                            for (int j = 0; j < 3; ++j) older_eye_to_map[3 * k + j] = c[static_cast<std::size_t>(4 * k + j)];
                            older_eye_to_map[9 + k] = c[static_cast<std::size_t>(12 + k)];
                        }
                    }
                    apply_shadow(scratch_, flip_.shadow, eye_to_map, scene_moved ? proj_t : nullptr, older ? &before : nullptr,
                                 older_eye_to_map, static_cast<float>(t));
                }
            }
            const Setup &of = now[i].setup;
            if (!flames_.empty() && of.through && !of.clear) draw_flames(scratch_, flip_.fire_view);
            if (of.fire.kind == fire::Kind::Flames || of.fire.kind == fire::Kind::Candles) {
                // The upload is not read back: the batch's vertices at this moment once more.
                fire_batch_.clear();
                if (made_again(now[i])) {
                    for (std::size_t k = replay_.first_chunk[i]; k < replay_.chunks.size() && replay_.chunks[k].batch == i; ++k) {
                        const std::span<const GpuVertex> placed = replay_.placed(k);
                        fire_batch_.insert(fire_batch_.end(), placed.begin(), placed.end());
                    }
                } else {
                    fire_batch_.assign(staging_.begin() + static_cast<std::ptrdiff_t>(ranges_[i].staged),
                                       staging_.begin() + static_cast<std::ptrdiff_t>(ranges_[i].staged + ranges_[i].count));
                }
                if (gather_flame(of, t, fire_batch_)) continue;
                if (of.fire.kind == fire::Kind::Candles && of.fire.level >= fire::kSoftLight) {
                    draw_candles(of, scratch_, t, fire_batch_);
                    continue;
                }
            }
            if (smaa_pending && (key_reg(now[i].setup.key, kClearMode) & 1u) == 0) {
                if (!now[i].setup.through) {
                    smaa_scene = true;
                } else if (smaa_scene) {
                    smaa_pending = false;
                    apply_smaa(scratch_);
                }
            }
            // Whether it is an effect drawn without depth: worked out the first time this flip's batch is drawn, then kept.
            std::uint8_t &checked = between_checks_[i];
            if ((checked & 2u) == 0u) {
                checked = 2u;
                if (shadows_on && shadow_->effect(shadow_batch(now[i].setup), vertices)) checked |= 1u;
            }
            const bool blended = now[i].setup.pipeline.blend != 0;
            if (blended || ((checked & 1u) != 0u && now[i].setup.pipeline.depth_write != 0)) {
                effect_setup_ = now[i].setup;
                if ((checked & 1u) != 0u) effect_setup_.pipeline.depth_write = 0;
                effect_setup_.target = &scratch_;
                soften(effect_setup_, vertices);
                draw_vertices(effect_setup_, scratch_, part, static_cast<std::uint32_t>(ranges_[i].count));
            } else {
                draw_vertices(now[i].setup, scratch_, part, static_cast<std::uint32_t>(ranges_[i].count));
            }
            // Effects move and fade between two flips. With the flip's mask, the ground beside a moving cloud lost its shade, and got it
            // back, 30 times a second: this picture's shadows take a mask of what it shows.
            if (v2 && shadow_pending && now[i].mask.wanted && replay_.effects_change() && frame_ - flip_.frame <= 1u) {
                shadow_mask_effect(now[i].setup, scratch_, part, static_cast<std::uint32_t>(ranges_[i].count), now[i].mask, blended ? effect_setup_ : now[i].setup, true);
            }
        }
    }
    if (!flames_.empty()) draw_flames(scratch_, flip_.fire_view);
    if (smaa_pending && smaa_scene) apply_smaa(scratch_);
    end_pass();
    cost_.draw_us += us(t_state, Clock::now()); // recording the state and the draws: one figure here
    ++cost_.pictures;
    ++pacing_totals_[PacingEvent::Generated];
    cost_.batches += now.size();
    cost_.vertices += total;
    return true;
}

void VulkanBackend::show_between(float phase) {
    showing_between_ = true;
    gpu::FlipTrace::get().mark("picture", static_cast<int>(phase * 100.0f));
    const std::uint64_t cpu = thread_cpu_ns();
    if (!render_between(phase)) { // no memory for it: the flip's own picture takes its place, now
        showing_between_ = false;
        show_final();
        return;
    }
    gpu::FlipTrace::get().mark("drawn");
    dump_phase_ = phase;
    meant_at_ = meant(phase);
    plan_log(phase);
    ++pictures_made_;
    show(&scratch_.color, flip_.uv_max[0], flip_.uv_max[1], flip_.aspect, scratch_.glowing != 0 ? &scratch_.glow : nullptr);
    dump_phase_ = -1.0f;
    meant_at_ = {};
    between_spent_ms_ += static_cast<double>(thread_cpu_ns() - cpu) / 1e6; // all of it, as the flip's CPU time counts
    showing_between_ = false;
    gpu::FlipTrace::get().mark("made", static_cast<int>((thread_cpu_ns() - cpu) / 10000u)); // its CPU time, in hundredths of a millisecond
}

// Debugging: MHF_PLAN_LOG=1 prints 16 pictures in a row, every 2000th: the flip's gap, how many were planned, which this is.
void VulkanBackend::plan_log(float phase) const {
    static const bool on = std::getenv("MHF_PLAN_LOG") != nullptr;
    if (!on || shown_ % 2000u >= 16u) return;
    const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
    std::fprintf(stderr, "[plan] gap %.2f planned %d phase %.2f: %.2f after the flip, meant %.2f\n", ms(pacing_.interval), afforded_,
                 static_cast<double>(phase), ms(Clock::now() - flipped_at_), ms(meant_at_ - flipped_at_));
}

// When the picture at `phase` of the flip being shown was meant to show: the first as the flip came, evenly from there.
std::chrono::steady_clock::time_point VulkanBackend::meant(float phase) const {
    const double steps = static_cast<double>(phase) - 1.0 / static_cast<double>(std::max(afforded_, 1));
    return flipped_at_ + std::chrono::duration_cast<Clock::duration>(pacing_.interval * std::max(steps, 0.0));
}

void VulkanBackend::show_final() {
    pacing_.active = false;
    dump_phase_ = 1.0f;
    meant_at_ = meant(1.0f);
    plan_log(1.0f);
    gpu::FlipTrace::get().mark("final");
    ++pictures_made_;
    const auto drawn = targets_.find(flip_.address);
    const bool glows = flip_.glowing != 0 && drawn != targets_.end() && drawn->second.glowing == flip_.glowing;
    show(&slots_[flip_.final_slot], flip_.uv_max[0], flip_.uv_max[1], flip_.aspect, glows ? &drawn->second.glow : nullptr);
    dump_phase_ = -1.0f;
    meant_at_ = {};
}

void VulkanBackend::flush_pictures() {
    if (pacing_.active && even_pictures_) {
        while (pacing_.active && ++even_step_ < afforded_) show_between(static_cast<float>(even_step_) / static_cast<float>(afforded_));
    }
    if (pacing_.active) {
        if (live_->frame_pacing.active() && pacing_.phase_at(pacing_.next_due) < 0.999f) {
            ++pacing_totals_[PacingEvent::IntermediatePreemptedByFlip];
        }
        show_final(); // the next flip came before this one was fully shown
    }
}

// Called by the GE worker when the next picture is due (and it has no display list to run). Draws the picture for
// this moment, however late it is, and asks to be called again one step later; the flip's own picture closes it.
// An in-between picture in the middle of a display list, where one batch has ended and the next has not begun (as the
// OpenGL renderer does): the list is not cut, nor any batch, and textures that change are made anew (texture_for), so
// what the flip being shown uses is all there. Not once the list has begun to draw again a render target the flip's
// batches read as a texture: it would show half drawn.
void VulkanBackend::tick_mid_list() {
    if ((++mid_list_checks_ & 7u) != 0) return;
    const auto now = Clock::now();
    if (now < pacing_.next_due || flip_.now == nullptr) return;
    if (replay_.tasks().busy(flip_work_)) return; // a helper's still: the list goes on meanwhile
    for (const TapeEntry &e : *flip_.now) {
        if (e.setup.sampled_target == 0) continue;
        const auto it = targets_.find(e.setup.sampled_target - 1u);
        if (it != targets_.end() && it->second.last_draw == frame_) return;
    }
    tick();
    mid_list_time_ += Clock::now() - now;
}

void VulkanBackend::tick() {
    if (!pacing_.active) {
        redraw_menu();
        return;
    }
    if (failed_) {
        pacing_.active = false;
        return;
    }
    // Before the moment is read (waiting for it does not count as the picture's time). Nothing else to do here: a
    // helper that wakes up a little later takes it off this thread, which runs the game's lists.
    finish_flip_work(std::chrono::microseconds{2000});
    const auto now = Clock::now();
    pacing_.anchor(now);
    if (even_pictures_) {
        if (++even_step_ >= afforded_) show_final();
        else show_between(static_cast<float>(even_step_) / static_cast<float>(afforded_));
        return;
    }
    float phase = pacing_.phase_at(now);
    // Where the display shows each picture at the moment it was meant for, one that is late is still made in its turn: left
    // out, the next would come a step too far on. Not once the flip's time is over.
    const float in_turn = static_cast<float>(pictures_made_ + 1) / static_cast<float>(std::max(afforded_, 1));
    const bool catching_up = vk::present_late_hook != nullptr && phase > in_turn + 0.01f;
    if (catching_up) phase = in_turn;
    // A tick can run a little past its due time and still draw the same phase.
    if (live_->frame_pacing.active() && now > pacing_.next_due) {
        ++pacing_totals_[PacingEvent::TickPastDue];
        const float due_phase = pacing_.phase_at(pacing_.next_due);
        if (due_phase < 0.999f && phase > due_phase) {
            ++pacing_totals_[phase >= 0.999f ? PacingEvent::IntermediateReplacedByFinal : PacingEvent::IntermediateAdvanced];
        }
    }
    if (phase >= 0.999f) {
        show_final();
        return;
    }
    show_between(phase);
    if (!pacing_.active) return;
    pacing_.schedule_next(now);
    if (catching_up) pacing_.next_due = now; // the next one is due already
}

// The player changed the frame rate: from the next picture on, the game's flips are followed by the new number of
// in-between pictures (or by none).
void VulkanBackend::apply_live_fps() {
    const int fps = live_->fps.exchange(0);
    if (fps <= 0) return;
    const int factor = std::clamp((fps + 15) / 30, 1, 6);
    if (factor == factor_) return;
    factor_ = factor;
    interpolate_ = factor > 1;
    if (!interpolate_) leave_load(); // nothing tells it of the flips then
    finish_flip_work(); // first: a helper may still read this flip's batches and the ones before
    // The in-between pictures of the flip being shown that are still to come draw from previous_: they are left out, its own
    // picture shows now.
    if (pacing_.active) show_final();
    flip_.now = nullptr;
    previous_valid_ = false;
    spare_.give_back(previous_);
    std::fprintf(stderr, "[vulkan] frame rate now %d fps\n", factor_ * 30);
}

} // namespace

std::unique_ptr<gpu::Backend> make_vulkan_backend(vk::Context &context, vk::PictureTarget *target, int scale,
                                                  psprecomp::GuestMemory &memory, TextureFilter texture_filter,
                                                  OverlayImage *overlay, LiveSettings *live, int target_fps) {
    if (const char *v = std::getenv("MHF_FPS")) target_fps = std::atoi(v); // testing aid
    // The game flips at 30 fps: the output rate is a whole multiple of it, from 1x (as the game) to 6x (180 fps).
    const int factor = std::clamp((target_fps + 15) / 30, 1, 6);
    auto backend = std::make_unique<VulkanBackend>(context, target, scale, memory, texture_filter, overlay, live, factor);
    if (!backend->init()) {
        std::fprintf(stderr, "[vulkan] the renderer could not start\n");
        return nullptr;
    }
    return backend;
}

} // namespace mhf::psp
