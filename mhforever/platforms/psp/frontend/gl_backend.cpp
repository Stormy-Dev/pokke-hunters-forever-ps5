// OpenGL 3.3 drawing for the GE. See gl_backend.hpp and docs/05-runtime-hle.md §6.
//
// Model: every framebuffer address the game draws to gets a render target (color texture + depth buffer) at
// `scale` times the PSP resolution. Primitives arrive in screen space from the Ge; consecutive ones with the same
// draw state are batched into one draw call. Textures are decoded once and cached by content hash; a texture that
// lives inside a render target is sampled from that target directly (render-to-texture effects). Block transfers out
// of a render target are done on the GPU. The displayed framebuffer is drawn to the window, letterboxed, when the
// game flips; one the GE has not drawn (CPU-made screens, movies) is uploaded from guest memory instead.

#include "gl_backend.hpp"
#include "gl_shaders.hpp"
#include "fps_counter.hpp"
#include "frame_matching.hpp"
#include "hud_layout.hpp"
#include "mapped_memory.hpp"
#include "picture_rate.hpp"
#include "shadow_geometry.hpp"
#include "shadow_planner.hpp"
#include "sharpness_blade.hpp"
#include "smaa_shaders.hpp"
#include "hd_text.hpp"
#include "texture_images.hpp"
#include "texture_pack.hpp"
#include "texture_replacer.hpp"
#include "overlay/painter.hpp"
#include "mhf/psp/font_glyphs.hpp"
#include "mhf/psp/host_threads.hpp"

#include "four.hpp"
#include "ge.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <optional>
#include <functional>
#include <future>
#include <ranges>
#include <set>
#include <span>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>
#include <cctype>
#include <cstring>
#include <unordered_set>
#include <string>
#include <vector>

namespace mhf::psp {

namespace {

using shadow::KeptRange;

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
    kOffsetY = 0x4D,
};

// Registers whose value changes how a primitive is drawn (anything else only affects vertex processing).
// GL_TEXTURE_MAX_ANISOTROPY and GL_MAX_TEXTURE_MAX_ANISOTROPY (the same values in OpenGL 4.6 and its extensions; not every
// header has them).
constexpr GLenum kGlTextureMaxAnisotropy = 0x84FE;
constexpr GLenum kGlMaxTextureMaxAnisotropy = 0x84FF;

constexpr std::array<std::uint32_t, 36> kStateRegs = {
    kVertexType, kTextureMapEnable, kFogEnable, kAlphaBlendEnable, kAlphaTestEnable, kZTestEnable,
    kStencilTestEnable, kShadeMode, kFramebufPtr, kFramebufWidth, kTexAddr0, kTexBufWidth0, kClutAddr,
    kClutAddrUpper, kTexSize0, kTexMode, kTexFormat, kClutFormat, kTexFilter, kTexWrap, kTexFunc, kTexEnvColor,
    kFogColor, kFramebufPixFormat, kClearMode, kScissor1, kScissor2, kMinZ, kMaxZ, kAlphaTest, kZTest, kBlendMode,
    kBlendFixedA, kBlendFixedB, kZWriteDisable, kMaskRgb,
};

// OpenGL 1.x entry points (not every platform header declares pointer types for them).
#ifndef APIENTRY
#define APIENTRY
#endif
using MhfGetString = const GLubyte *(APIENTRY *)(GLenum);
using MhfGetError = GLenum(APIENTRY *)();
using MhfViewport = void(APIENTRY *)(GLint, GLint, GLsizei, GLsizei);
using MhfScissor = void(APIENTRY *)(GLint, GLint, GLsizei, GLsizei);
using MhfEnable = void(APIENTRY *)(GLenum);
using MhfDisable = void(APIENTRY *)(GLenum);
using MhfClear = void(APIENTRY *)(GLbitfield);
using MhfClearColor = void(APIENTRY *)(GLfloat, GLfloat, GLfloat, GLfloat);
using MhfColorMask = void(APIENTRY *)(GLboolean, GLboolean, GLboolean, GLboolean);
using MhfDepthMask = void(APIENTRY *)(GLboolean);
using MhfDepthFunc = void(APIENTRY *)(GLenum);
using MhfPolygonOffset = void(APIENTRY *)(GLfloat, GLfloat);
using MhfGenTextures = void(APIENTRY *)(GLsizei, GLuint *);
using MhfDeleteTextures = void(APIENTRY *)(GLsizei, const GLuint *);
using MhfBindTexture = void(APIENTRY *)(GLenum, GLuint);
using MhfTexImage2D = void(APIENTRY *)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
using MhfTexSubImage2D = void(APIENTRY *)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
using MhfCompressedTexImage2D = void(APIENTRY *)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
using MhfTexParameteri = void(APIENTRY *)(GLenum, GLenum, GLint);
using MhfTexParameterf = void(APIENTRY *)(GLenum, GLenum, GLfloat);
using MhfGetIntegerv = void(APIENTRY *)(GLenum, GLint *);
using MhfGetFloatv = void(APIENTRY *)(GLenum, GLfloat *);
using MhfGetStringi = const GLubyte *(APIENTRY *)(GLenum, GLuint);
using MhfPixelStorei = void(APIENTRY *)(GLenum, GLint);
using MhfDrawArrays = void(APIENTRY *)(GLenum, GLint, GLsizei);
using MhfReadPixels = void(APIENTRY *)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);

// ---------------------------------------------------------------- OpenGL entry points

#define MHF_GL_FUNCTIONS(X)                                                                                        \
    X(MhfGetString, GetString, glGetString)                                                                  \
    X(MhfGetError, GetError, glGetError)                                                                     \
    X(MhfViewport, Viewport, glViewport)                                                                     \
    X(MhfScissor, Scissor, glScissor)                                                                        \
    X(MhfEnable, Enable, glEnable)                                                                           \
    X(MhfDisable, Disable, glDisable)                                                                        \
    X(MhfClear, Clear, glClear)                                                                              \
    X(MhfClearColor, ClearColor, glClearColor)                                                               \
    X(MhfColorMask, ColorMask, glColorMask)                                                                  \
    X(MhfDepthMask, DepthMask, glDepthMask)                                                                  \
    X(MhfPolygonOffset, PolygonOffset, glPolygonOffset)                                                      \
    X(MhfDepthFunc, DepthFunc, glDepthFunc)                                                                  \
    X(PFNGLBLENDFUNCSEPARATEPROC, BlendFuncSeparate, glBlendFuncSeparate)                                          \
    X(PFNGLBLENDEQUATIONSEPARATEPROC, BlendEquationSeparate, glBlendEquationSeparate)                              \
    X(PFNGLBLENDCOLORPROC, BlendColor, glBlendColor)                                                               \
    X(MhfGenTextures, GenTextures, glGenTextures)                                                            \
    X(MhfDeleteTextures, DeleteTextures, glDeleteTextures)                                                   \
    X(MhfBindTexture, BindTexture, glBindTexture)                                                            \
    X(MhfTexImage2D, TexImage2D, glTexImage2D)                                                               \
    X(MhfTexSubImage2D, TexSubImage2D, glTexSubImage2D)                                                      \
    X(MhfCompressedTexImage2D, CompressedTexImage2D, glCompressedTexImage2D)                                 \
    X(MhfTexParameteri, TexParameteri, glTexParameteri)                                                      \
    X(MhfTexParameterf, TexParameterf, glTexParameterf)                                                      \
    X(MhfGetIntegerv, GetIntegerv, glGetIntegerv)                                                            \
    X(MhfGetFloatv, GetFloatv, glGetFloatv)                                                                  \
    X(MhfGetStringi, GetStringi, glGetStringi)                                                               \
    X(PFNGLACTIVETEXTUREPROC, ActiveTexture, glActiveTexture)                                                      \
    X(MhfPixelStorei, PixelStorei, glPixelStorei)                                                            \
    X(PFNGLGENERATEMIPMAPPROC, GenerateMipmap, glGenerateMipmap)                                                   \
    X(PFNGLGENFRAMEBUFFERSPROC, GenFramebuffers, glGenFramebuffers)                                                \
    X(PFNGLDELETEFRAMEBUFFERSPROC, DeleteFramebuffers, glDeleteFramebuffers)                                       \
    X(PFNGLBINDFRAMEBUFFERPROC, BindFramebuffer, glBindFramebuffer)                                                \
    X(PFNGLFRAMEBUFFERTEXTURE2DPROC, FramebufferTexture2D, glFramebufferTexture2D)                                 \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, FramebufferRenderbuffer, glFramebufferRenderbuffer)                        \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, CheckFramebufferStatus, glCheckFramebufferStatus)                           \
    X(PFNGLGENRENDERBUFFERSPROC, GenRenderbuffers, glGenRenderbuffers)                                             \
    X(PFNGLDELETERENDERBUFFERSPROC, DeleteRenderbuffers, glDeleteRenderbuffers)                                    \
    X(PFNGLBINDRENDERBUFFERPROC, BindRenderbuffer, glBindRenderbuffer)                                             \
    X(PFNGLRENDERBUFFERSTORAGEPROC, RenderbufferStorage, glRenderbufferStorage)                                    \
    X(PFNGLBLITFRAMEBUFFERPROC, BlitFramebuffer, glBlitFramebuffer)                                                \
    X(PFNGLCREATESHADERPROC, CreateShader, glCreateShader)                                                         \
    X(PFNGLSHADERSOURCEPROC, ShaderSource, glShaderSource)                                                         \
    X(PFNGLCOMPILESHADERPROC, CompileShader, glCompileShader)                                                      \
    X(PFNGLGETSHADERIVPROC, GetShaderiv, glGetShaderiv)                                                            \
    X(PFNGLGETSHADERINFOLOGPROC, GetShaderInfoLog, glGetShaderInfoLog)                                             \
    X(PFNGLCREATEPROGRAMPROC, CreateProgram, glCreateProgram)                                                      \
    X(PFNGLDELETEPROGRAMPROC, DeleteProgram, glDeleteProgram)                                                      \
    X(PFNGLATTACHSHADERPROC, AttachShader, glAttachShader)                                                         \
    X(PFNGLLINKPROGRAMPROC, LinkProgram, glLinkProgram)                                                            \
    X(PFNGLGETPROGRAMIVPROC, GetProgramiv, glGetProgramiv)                                                         \
    X(PFNGLGETPROGRAMINFOLOGPROC, GetProgramInfoLog, glGetProgramInfoLog)                                          \
    X(PFNGLUSEPROGRAMPROC, UseProgram, glUseProgram)                                                               \
    X(PFNGLGETUNIFORMLOCATIONPROC, GetUniformLocation, glGetUniformLocation)                                       \
    X(PFNGLUNIFORM1IPROC, Uniform1i, glUniform1i)                                                                  \
    X(PFNGLUNIFORM1FPROC, Uniform1f, glUniform1f)                                                                  \
    X(PFNGLUNIFORM2FPROC, Uniform2f, glUniform2f)                                                                  \
    X(PFNGLUNIFORM3FPROC, Uniform3f, glUniform3f)                                                                  \
    X(PFNGLUNIFORM3IPROC, Uniform3i, glUniform3i)                                                                  \
    X(PFNGLUNIFORM4FPROC, Uniform4f, glUniform4f)                                                                  \
    X(PFNGLGENVERTEXARRAYSPROC, GenVertexArrays, glGenVertexArrays)                                                \
    X(PFNGLBINDVERTEXARRAYPROC, BindVertexArray, glBindVertexArray)                                                \
    X(PFNGLGENBUFFERSPROC, GenBuffers, glGenBuffers)                                                               \
    X(PFNGLBINDBUFFERPROC, BindBuffer, glBindBuffer)                                                               \
    X(PFNGLBUFFERDATAPROC, BufferData, glBufferData)                                                               \
    X(PFNGLMAPBUFFERRANGEPROC, MapBufferRange, glMapBufferRange)                                                   \
    X(PFNGLUNMAPBUFFERPROC, UnmapBuffer, glUnmapBuffer)                                                            \
    X(PFNGLFENCESYNCPROC, FenceSync, glFenceSync)                                                                  \
    X(PFNGLCLIENTWAITSYNCPROC, ClientWaitSync, glClientWaitSync)                                                   \
    X(PFNGLDELETESYNCPROC, DeleteSync, glDeleteSync)                                                               \
    X(PFNGLVERTEXATTRIBPOINTERPROC, VertexAttribPointer, glVertexAttribPointer)                                    \
    X(PFNGLENABLEVERTEXATTRIBARRAYPROC, EnableVertexAttribArray, glEnableVertexAttribArray)                        \
    X(MhfDrawArrays, DrawArrays, glDrawArrays)                                                                     \
    X(MhfReadPixels, ReadPixels, glReadPixels)

struct Gl {
#define MHF_GL_MEMBER(type, name, symbol) type name{};
    MHF_GL_FUNCTIONS(MHF_GL_MEMBER)
#undef MHF_GL_MEMBER
    bool load() {
        bool ok = true;
#define MHF_GL_LOAD(type, name, symbol)                                                                            \
    name = reinterpret_cast<type>(SDL_GL_GetProcAddress(#symbol));                                                 \
    if (name == nullptr) {                                                                                         \
        std::fprintf(stderr, "[gl] missing %s\n", #symbol);                                                       \
        ok = false;                                                                                                \
    }
        MHF_GL_FUNCTIONS(MHF_GL_LOAD)
#undef MHF_GL_LOAD
        return ok;
    }
};

// ---------------------------------------------------------------- shaders (gl_shaders.hpp)

using namespace gl_shaders;

// ---------------------------------------------------------------- pixel helpers

std::uint32_t expand(std::uint32_t v, int bits) {
    return bits == 5 ? (v << 3u) | (v >> 2u) : bits == 6 ? (v << 2u) | (v >> 4u) : (v << 4u) | v;
}

// PSP framebuffer pixel (format 0..3) to ABGR8888.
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

void unpack_rgb(std::uint32_t c, float out[3]) {
    out[0] = static_cast<float>(c & 0xFFu) / 255.0f;
    out[1] = static_cast<float>((c >> 8u) & 0xFFu) / 255.0f;
    out[2] = static_cast<float>((c >> 16u) & 0xFFu) / 255.0f;
}

struct GpuVertex {
    float x, y, z, inv_w;
    float u, v;
    std::uint8_t color[4];
    std::uint8_t spec[4];
    float fog;
};

using DrawKey = std::array<std::uint32_t, kStateRegs.size() + 2>;

// The value of a state register as it was when `key` was captured (kStateRegs plus the alpha mask).
// Where each register sits in a DrawKey (-1: not a draw-state register).
constexpr std::array<int, 256> kKeyIndex = [] {
    std::array<int, 256> index{};
    index.fill(-1);
    for (std::size_t i = 0; i < kStateRegs.size(); ++i) index[kStateRegs[i] & 0xFFu] = static_cast<int>(i);
    return index;
}();

std::uint32_t key_reg(const DrawKey &key, std::uint32_t reg) {
    if (reg == kMaskAlpha) return key[kStateRegs.size() + 1];
    const int i = kKeyIndex[reg & 0xFFu];
    return i >= 0 ? key[static_cast<std::size_t>(i)] : 0; // not a draw-state register: nothing here reads one
}

// Everything needed to set up OpenGL for a batch of primitives: the registers plus what was resolved from guest
// memory when the batch started (the texture and the render target).
struct DrawSetup {
    DrawKey key{};
    GLuint texture{};     // 0: untextured
    float uv_xform[4]{1, 1, 0, 0};
    bool texture_mips{};          // a texture pack image: mipmapped filtering over the levels it has, anisotropic
    std::uint8_t texture_filter{}; // a texture pack's [filtering] for it: 0 the game's, 1 nearest, 2 linear
    bool texture_hd_text{};       // HD glyph page or built-in HD text texture (preserved smooth under Nearest)
    bool through{};
    float tex_width{1}, tex_height{1};
    Backdrop backdrop{};
    std::uint32_t target{}; // VRAM offset of the render target
    bool self_sampled{};    // the texture is a copy of the target being drawn: it cannot be replayed later
    bool haze{};            // haze on the game's list: the projected shadows must come before it
    std::uint64_t tex_hash{}; // the texture's, for the shadows
    bool listed{};            // on one of the shadows' lists of textures
    std::uint32_t largest_draw{}; // triangles of the largest single draw in the batch
    std::uint32_t layer{0xFFFFu}; // the game's layer its draws are in (gpu::DrawInfo::kNoLayer: none)
    bool moving{true};            // not one of the map's own textures (see fx_map_textures_)
    float hud[3]{1, 0, 0};  // HUD size: the scale of a 2D draw and the point it shrinks toward (its scissor follows)
    bool hud_clamp{};       // and its texture coordinates stay inside the texture (no repeating pattern)
    // Widescreen: a 2D draw over a widened 3D picture, narrowed by wide[0] (1 / the stretch) toward x = wide[1] (the
    // left edge, the middle or the right edge), so that it keeps its shape once the picture is stretched to the window.
    float wide[2]{1, 240};
    bool wide_names{}; // names over hunters, each narrowed toward its own middle (or a HUD's text of both sides): the scissor stays
    // Widescreen: a 3D overlay sized to the PSP's picture (a snowstorm's darkening in front of the camera), widened by
    // this much around x 240 so it still covers the wider picture; 1: none.
    float overlay_stretch{1};
};

// The camera a vertex was placed with: view and projection matrices, viewport and screen offset.
struct Camera {
    std::array<float, 12> view{};
    std::array<float, 16> proj{};
    std::array<float, 8> viewport{}; // x, y, z scale; x, y, z center; x, y offset
    bool operator==(const Camera &) const = default;
};
constexpr std::uint16_t kNoCamera = 0xFFFF;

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

// Where a register sits in a DrawKey.
constexpr std::size_t state_index(std::uint32_t reg) {
    for (std::size_t i = 0; i < kStateRegs.size(); ++i) {
        if (kStateRegs[i] == reg) return i;
    }
    return kStateRegs.size();
}

// Effects: blended and not writing depth (particles such as dust and smoke, but also layers such as the snow over the
// terrain).
bool is_effect(const DrawKey &key) {
    return (key[state_index(kAlphaBlendEnable)] & 1u) != 0 && (key[state_index(kZWriteDisable)] & 1u) != 0;
}

// A particle system reuses the memory of a particle that ended for a new one somewhere else, and the points are paired
// by that memory: moving them back drew the new particle on its way from the old one (fragments around the footsteps at
// 180 fps). A triangle of a reused particle jumps several times its own size in one flip, which the triangles of a layer
// such as the snow over the terrain never do (measured: none in a run through the village), although their points shift
// a little every flip and need their pairing. So in an effect, a piece (triangles joined by shared points) in which any
// fully paired triangle jumped more than twice its own size is drawn where this flip put it, through the interpolated
// camera, as a whole so that no shared point is torn apart. Everything else keeps its pairing.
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

// Triangles of one draw that follow one another in a batch.
struct RawRun {
    std::uint32_t draw, count;
};

// How many times each key was seen (open addressing: made again every flip, so it allocates nothing once it has grown).
class KeyCounts {
public:
    void reset(std::size_t keys) {
        std::size_t capacity = 64;
        while (capacity < keys * 2) capacity <<= 1;
        slots_.assign(capacity, Slot{});
    }
    std::uint32_t &operator[](std::uint64_t key) {
        Slot &s = slots_[place(key)];
        s.key = key | (key == 0);
        return s.count;
    }
    [[nodiscard]] std::uint32_t count(std::uint64_t key) const { return slots_.empty() ? 0u : slots_[place(key)].count; }

private:
    struct Slot {
        std::uint64_t key{};
        std::uint32_t count{};
    };
    [[nodiscard]] std::size_t place(std::uint64_t key) const {
        key |= key == 0;
        const std::size_t mask = slots_.size() - 1;
        std::size_t i = static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 20u) & mask;
        while (slots_[i].key != 0 && slots_[i].key != key) i = (i + 1) & mask;
        return i;
    }
    std::vector<Slot> slots_;
};

// One batch of primitives as it was drawn, kept to draw it again between two flips (frame interpolation).
struct TapeEntry {
    DrawSetup setup;
    std::vector<GpuVertex> vertices;
    std::vector<Origin> origins; // one per vertex
    std::vector<RawTriangle> raw; // interpolation v2: the batch's 3D triangles before clipping
    std::vector<RawRun> runs;     // and which draws they are of
    bool raw_complete = true;     // every primitive of the batch is among them (no 3D sprite, no point without a world)
};

// A copy of a finished picture (the last two are kept).
struct Slot {
    GLuint texture{}, fbo{};
    GLsizei width{}, height{};
};

// The `shown` name of a cached texture drawn with its HD text page (the page's texture is not the slot's own).
constexpr const char *kHdTextImage = "hd-text:";

std::uint8_t to_byte(float v) { return static_cast<std::uint8_t>(std::clamp(v, 0.0f, 255.0f) + 0.5f); }

// ---------------------------------------------------------------- the backend

// Splits work between the drawing thread and up to three helpers, which sleep in between. The drawing thread starts at once
// and only waits for the helpers that took part: one that wakes up late finds nothing left to do.
class Crew {
public:
    Crew() = default;
    Crew(const Crew &) = delete;
    Crew &operator=(const Crew &) = delete;
    ~Crew() {
        {
            std::lock_guard lock(mutex_);
            quit_ = true;
        }
        wake_.notify_all();
        for (std::thread &t : threads_) t.join();
    }

    // Runs `work(from, to)` over [0, count) in pieces of `grain` items, from several threads at a time.
    void run(std::size_t count, std::size_t grain, const std::function<void(std::size_t, std::size_t)> &work) {
        const unsigned cores = std::thread::hardware_concurrency();
        if (count <= grain || cores < 3) {
            if (count > 0) work(0, count);
            return;
        }
        {
            std::lock_guard lock(mutex_);
            if (threads_.empty()) {
                for (unsigned k = 1; k < std::min(4u, cores - 1u); ++k) threads_.emplace_back([this] { help(); });
            }
            work_ = &work;
            count_ = count;
            grain_ = grain;
            next_.store(0, std::memory_order_relaxed);
            ++job_;
        }
        wake_.notify_all();
        take(work, count, grain);
        std::unique_lock lock(mutex_);
        work_ = nullptr;
        done_.wait(lock, [this] { return busy_ == 0; });
    }

private:
    void take(const std::function<void(std::size_t, std::size_t)> &work, std::size_t count, std::size_t grain) {
        for (;;) {
            const std::size_t from = next_.fetch_add(grain, std::memory_order_relaxed);
            if (from >= count) return;
            work(from, std::min(count, from + grain));
        }
    }
    void help() {
        std::uint64_t last = 0;
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [&] { return quit_ || (work_ != nullptr && job_ != last); });
            if (quit_) return;
            last = job_;
            const auto *work = work_;
            const std::size_t count = count_, grain = grain_;
            ++busy_;
            lock.unlock();
            take(*work, count, grain);
            lock.lock();
            if (--busy_ == 0) done_.notify_one();
        }
    }

    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_, done_;
    const std::function<void(std::size_t, std::size_t)> *work_{};
    std::size_t count_{}, grain_{};
    std::atomic<std::size_t> next_{0};
    std::uint64_t job_{};
    int busy_{};
    bool quit_{};
};

class GlBackend final : public gpu::Backend {
public:
    GlBackend(SDL_Window *window, int scale, psprecomp::GuestMemory &memory, TextureFilter texture_filter,
              OverlayImage *overlay, int factor, LiveSettings *live)
        : window_(window), scale_(std::max(1, scale)), memory_(memory), live_(live != nullptr ? live : &own_live_),
          overlay_(overlay), factor_(std::clamp(factor, 1, 6)), interpolate_(factor > 1), picture_rate_(factor_) {
        world_scale_ = live_->world_scale;
        if (live == nullptr) own_live_.texture_filter = texture_filter;
        shadow_ = std::make_unique<shadow::Planner>(*live_);
        replacer_ = std::make_unique<textures::Replacer>(live_->texture_pack_folder, live_->texture_pack_game,
                                                         live_->builtin_textures_folder, live_->other_texture_pack_folder);
        pack_budget_ = replacer_->budget();
#if defined(MHF_GLES)
        // The images are kept as ASTC (a quarter of the size) where the graphics card reads it, or the system closes the game.
        astc_ = SDL_GL_ExtensionSupported("GL_KHR_texture_compression_astc_ldr");
        std::fprintf(stderr, "[textures] ASTC: %s\n", astc_ ? "yes" : "no");
#endif
        hd_text_ = std::make_unique<HdText>(memory_, live_->builtin_textures_folder, replacer_->log());
    }

    ~GlBackend() override {
#if defined(__ANDROID__)
        SDL_RemoveEventWatch(&GlBackend::watch_app, this);
#endif
        if (context_ != nullptr) SDL_GL_DestroyContext(context_);
    }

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

    [[nodiscard]] gpu::GuardBand guard_band() const override { return gpu::guard_band_for(hud_.stretch()); }

    void draw_started(const gpu::DrawInfo &draw) override {
        ++draw_serial_; // the GE's state can only have changed since the last draw
        if (draw.layer != draw_layer_) draw_batch(); // a batch holds draws of one layer (see size_hud)
        draw_layer_ = draw.layer;
        // Nor does a batch mix what hangs on the camera with the scene, or two such sheets (HudLayout::note_3d).
        hud_.begin_draw({draw.world, draw.view, draw.vertex_address, draw.index_address != 0, draw.through, draw.same_state},
                        live_->world_scale, [this] { draw_batch(); });
        draw_triangles_ = 0;
        shadow_->begin_draw(draw, frame_);
        if (!interpolate_) return;
        draw_use_ = ++draw_uses_[draw.vertex_address];
        recording_.push_back(interpolation::summarize(draw));
        if (world_scale_ != 1.0f) interpolation::rescale(recording_.back(), world_scale_);
        recording_viewports_.push_back(draw.viewport);
    }

    void triangle_unclipped(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b, const gpu::Vertex &c) override {
        if (shadow_->hidden_round_shadow(ge, a, b, c)) return;
        if (shadow_->capturing()) {
            shadow_->capture(ge, a, b, c, [&] {
                prepare(ge);
                shadow::DrawFacts facts;
                facts.texture = setup_.texture;
                std::copy(setup_.uv_xform, setup_.uv_xform + 4, facts.xform);
                facts.target = setup_.target;
                facts.texture_hash = shadow_texture_hash_;
                facts.holes = shadow_texture_holes_;
                facts.zone = shadow_texture_zone_;
                return facts;
            });
        }
        if (!interpolate_ || !v2_enabled_ || recording_.empty()) return;
        prepare(ge);
        if (!a.has_world || !b.has_world || !c.has_world) {
            raw_incomplete();
            return;
        }
        const bool flat = (ge.reg(kShadeMode) & 1u) == 0;
        RawTriangle t;
        t.draw = static_cast<std::uint32_t>(recording_.size() - 1);
        {
            // Where the draw's geometry is (interpolation::DrawSummary::world_sum), for telling apart instances that
            // share a matrix.
            float t_world[3][3];
            for (int k = 0; k < 3; ++k) {
                t_world[0][k] = a.world[k] * world_scale_;
                t_world[1][k] = b.world[k] * world_scale_;
                t_world[2][k] = c.world[k] * world_scale_;
            }
            interpolation::add_world_points(recording_.back(), t_world[0], t_world[1], t_world[2]);
        }
        const gpu::Vertex *in[3] = {&a, &b, &c};
        for (int i = 0; i < 3; ++i) {
            const gpu::Vertex &v = *in[i];
            const gpu::Vertex &col = flat ? c : v; // flat shading: the last vertex's colour
            RawVertex &r = t.v[i];
            for (int k = 0; k < 3; ++k) r.world[k] = v.world[k] * world_scale_;
            r.u = v.u;
            r.v = v.v;
            r.color[0] = to_byte(col.r); r.color[1] = to_byte(col.g); r.color[2] = to_byte(col.b); r.color[3] = to_byte(col.a);
            r.spec[0] = to_byte(col.sr); r.spec[1] = to_byte(col.sg); r.spec[2] = to_byte(col.sb); r.spec[3] = 0;
            r.fog = v.fog;
        }
        raw_batch_.push_back(t);
        if (raw_runs_.empty() || raw_runs_.back().draw != t.draw) raw_runs_.push_back({t.draw, 0u});
        ++raw_runs_.back().count;
    }

    void sprite(const gpu::Ge &ge, const gpu::Vertex &a, const gpu::Vertex &b) override {
        prepare(ge);
        if (!through_) raw_incomplete(); // a 3D sprite: interpolation v2 cannot make this batch again
        gpu::Vertex tl = b, tr = b, bl = b, br = b;
        tl.x = a.x; tl.y = a.y; tl.u = a.u; tl.v = a.v;
        tr.x = b.x; tr.y = a.y; tr.u = b.u; tr.v = a.v;
        bl.x = a.x; bl.y = b.y; bl.u = a.u; bl.v = b.v;
        // A 2D sprite whose second corner is up and right (or down and left) of its first shows its texture turned a
        // quarter: the other two corners swap their texture coordinates (as the PSP draws it; PPSSPP does the same).
        // The bowgun and bow sight's vertical pieces are drawn so (issue #77): without this they came out stretched.
        if (through_ && ((a.x < b.x && a.y > b.y) || (a.x > b.x && a.y < b.y))) {
            std::swap(tr.u, bl.u);
            std::swap(tr.v, bl.v);
        }
        for (gpu::Vertex *v : {&tl, &tr, &bl, &br}) v->w = 1.0f; // sprites interpolate linearly
        push(tl, nullptr);
        push(tr, nullptr);
        push(bl, nullptr);
        push(tr, nullptr);
        push(br, nullptr);
        push(bl, nullptr);
        draw_triangles_ += 2;
        setup_.largest_draw = std::max(setup_.largest_draw, draw_triangles_);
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

    void block_transfer(std::uint32_t src, std::uint32_t src_stride, std::uint32_t sx, std::uint32_t sy,
                        std::uint32_t dst, std::uint32_t dst_stride, std::uint32_t dx, std::uint32_t dy,
                        std::uint32_t width, std::uint32_t height, std::uint32_t bpp) override;

    void flush() override;

    void present(std::uint32_t address, std::uint32_t stride, std::uint32_t pixel_format) override;

    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point> next_wakeup() const override {
        if (pacing_.active) return pacing_.next_due;
        if (overlay_ != nullptr) { // the menu is up: redraw it every refresh, even when the game shows nothing new
            std::lock_guard lock(overlay_->mutex);
            if (overlay_->continuous) return last_show_ + std::chrono::milliseconds(16);
        }
        return std::nullopt;
    }
    void tick() override;
    void waited(std::chrono::steady_clock::duration time) override { spare_ += time; }
    [[nodiscard]] std::chrono::steady_clock::duration tick_time() const override { return mid_list_time_; }

private:
    struct RenderTarget;
    // Draws a map of projected shadows (shadow::Planner) for `p`: `fbo` overrides the target map, and `moving_only` draws
    // over the kept scenery's map, skipping its fixed pieces. Consecutive passes over the same geometry share one upload to
    // shadow_vbo_.
    void draw_shadow_map(const shadow::Pass &p, shadow::MapGeometry &geometry, bool player, GLuint fbo = 0,
                         bool moving_only = false);
    // The low quality of a phone: cheaper shadows than a computer's. Without the mask of the see-through effects too, whose
    // target is as big as the picture and is changed to in the middle of the scene.
    bool shadow_light() const {
#if defined(MHF_GLES)
        return live_->shadow_quality.load(std::memory_order_relaxed) == 0;
#else
        return false;
#endif
    }
    bool shadow_setup();
    void run_shadow(RenderTarget &rt);
    // `proj`: the scene's projection (shadow::Pass::proj's elements) the picture was drawn with, when not the flip's.
    void apply_shadow(RenderTarget &rt, const shadow::Pass &p, const float *eye_to_map, const float *proj = nullptr);
    [[nodiscard]] shadow::Batch shadow_batch(const DrawSetup &setup) const;
    void apply_live_scale();
    void apply_live_fps();
    void set_factor(int factor);
    void build_blur(GLuint source, float uv_max_x, float uv_max_y);
    void draw_blurred_background(int window_w, int window_h);
    struct RenderTarget {
        std::uint32_t address{}; // VRAM offset
        std::uint32_t stride{};  // pixels per line
        std::uint32_t width{}, height{};
        std::uint32_t format{};
        GLuint fbo{}, color{}, depth{};
        std::uint64_t last_draw{}; // present count when last drawn by the GE
        std::uint64_t last_use{};
        std::uint64_t copied{}; // present count + 1 when last copied back to VRAM (copy_shown_to_vram), 0: never
        [[nodiscard]] std::uint32_t bytes_per_pixel() const { return format == 3 ? 4u : 2u; }
        [[nodiscard]] std::uint32_t end() const { return address + stride * height * bytes_per_pixel(); }
    };
    struct CachedTexture {
        GLuint texture{};
        std::uint64_t hash{};
        std::uint64_t texels{}; // the hash of its bytes alone (Ge::texture_hash)
        std::uint64_t checked_frame{~0ull};
        std::uint64_t checked_clut{~0ull};
        std::uint64_t last_use{};
        // Texture pack: the image drawn instead of the game's (`shown`: its texture is then pack_images_'s, not this
        // slot's), the one being decoded for it (its name and files, and the loader generation last looked at), the
        // part of the texture it covers, its [filtering], and the lowest row drawn in through mode (512-tall textures
        // are hashed down to it).
        bool mips{};
        std::uint8_t filter{};
        float uv_scale[2]{1.0f, 1.0f};
        std::string pending, shown; // being decoded; on the GPU
        std::vector<std::filesystem::path> pending_files;
        std::uint64_t pending_generation{~0ull};
        std::uint16_t max_seen_v{}, keyed_max_v{};
        float holes{-1.0f}; // projected shadows: the share of texels clearly transparent (alpha < 128); < 0: not counted yet
        int zone{-1};       // projected shadows: the part of a map its pack image belongs to, by its folder (-1: none)
        Backdrop backdrop{}; // one of the game's pictures that may fill a wider view
    };

    void prepare(const gpu::Ge &ge) {
        if (have_state_ && prepared_serial_ == draw_serial_) return; // the same draw: the same state
        prepared_serial_ = draw_serial_;
        DrawKey key{};
        for (std::size_t i = 0; i < kStateRegs.size(); ++i) key[i] = ge.reg(kStateRegs[i]);
        key[kStateRegs.size()] = static_cast<std::uint32_t>(ge.clut_generation());
        key[kStateRegs.size() + 1] = ge.reg(kMaskAlpha);
        if (have_state_ && key == state_key_) return;
        draw_batch();
        if (pacing_.active && mid_list_ < mid_list_most_) tick_mid_list();
        state_key_ = key;
        apply_state(ge);
        have_state_ = true;
    }

    void push(const gpu::Vertex &v, const gpu::Vertex *color_from) {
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
        gpu::Four::bytes(&c.r, g.color);
        const float second[4] = {c.sr, c.sg, c.sb, 0.0f};
        gpu::Four::bytes(second, g.spec);
        g.fog = v.fog;
        if (batch_.empty()) batch_layer_ = draw_layer_;
        batch_.push_back(g);
    }

    // Frame interpolation: the camera of the vertices being drawn (an index into cameras_), and where each recorded
    // vertex came from.
    std::uint16_t camera_for(const gpu::Ge &ge) {
        if (camera_ != kNoCamera && camera_generation_ == ge.camera_generation()) return camera_; // nothing was written
        camera_generation_ = ge.camera_generation();
        return find_camera(ge);
    }
    std::uint16_t find_camera(const gpu::Ge &ge) {
        Camera c;
        std::copy(ge.view_matrix().m.begin(), ge.view_matrix().m.end(), c.view.begin());
        std::copy(ge.proj_matrix().m.begin(), ge.proj_matrix().m.end(), c.proj.begin());
        c.viewport = {gpu::float24(ge.reg(kViewportXScale)), gpu::float24(ge.reg(kViewportYScale)),
                      gpu::float24(ge.reg(kViewportZScale)), gpu::float24(ge.reg(kViewportXCenter)),
                      gpu::float24(ge.reg(kViewportYCenter)), gpu::float24(ge.reg(kViewportZCenter)),
                      static_cast<float>(ge.reg(kOffsetX) & 0xFFFFu) / 16.0f,
                      static_cast<float>(ge.reg(kOffsetY) & 0xFFFFu) / 16.0f};
        if (camera_ < cameras_.size() && cameras_[camera_] == c) return camera_;
        for (std::size_t i = 0; i < cameras_.size(); ++i) {
            if (cameras_[i] == c) return camera_ = static_cast<std::uint16_t>(i);
        }
        if (cameras_.size() >= kNoCamera) return kNoCamera;
        cameras_.push_back(c);
        return camera_ = static_cast<std::uint16_t>(cameras_.size() - 1);
    }
    [[nodiscard]] std::uint64_t key_of(const gpu::Vertex &v) const {
        return v.source == 0 ? 0 : (static_cast<std::uint64_t>(draw_use_) << 32u) | v.source;
    }
    void record(const gpu::Vertex &x_from, const gpu::Vertex &y_from, std::uint16_t camera, bool sprite) {
        Origin o;
        std::copy(x_from.world, x_from.world + 3, o.x_world);
        std::copy(y_from.world, y_from.world + 3, o.y_world);
        o.x_key = key_of(x_from);
        o.y_key = key_of(y_from);
        o.camera = camera;
        o.sprite = sprite;
        batch_origins_.push_back(o);
    }
    void place_again(const TapeEntry &entry, const std::vector<Camera> &cameras, std::span<GpuVertex> vertices,
                     float t) const;

    void apply_state(const gpu::Ge &ge);
    void emit_state(const DrawSetup &setup, RenderTarget &rt);
    // A run of batches drawn in a row only sends the driver what changes from one to the next: a phone's driver takes
    // longer over the some forty calls of a batch's whole state than the GPU over its few triangles. `forget_state` before
    // the run and after anything else that uses OpenGL in the middle of it; batches that end up with the same state and
    // follow each other in the buffer are one draw call (`draw_range`, sent by `finish_run`).
    enum Sent : std::size_t {
        kSentProgram, kSentTexture, kSentTarget, kSentScissorTest, kSentScissor, kSentUvXform, kSentClear, kSentTexEnable,
        kSentColorMask, kSentDepthTest, kSentDepthFunc, kSentDepthMask, kSentAlphaFunc, kSentAlphaRef, kSentZRangeEnable,
        kSentZRange, kSentTexFunc, kSentEnv, kSentFogEnable, kSentFogColor, kSentBlend, kSentBlendColor, kSentBlendMode, kSentCount
    };
    using SentValue = std::array<std::uint32_t, 4>;
    std::array<SentValue, kSentCount> sent_{};
    std::array<bool, kSentCount> sent_known_{};
    std::unordered_map<GLuint, std::uint32_t> sent_params_; // per texture, the parameters emit_state last gave it
    std::size_t run_first_{}, run_count_{};
    void forget_state() {
        finish_run();
        sent_known_.fill(false);
    }
    template <typename Call>
    void send(Sent what, const SentValue &value, Call &&call) {
        if (sent_known_[what] && sent_[what] == value) return;
        finish_run(); // with the state it was collected under
        call();
        sent_[what] = value;
        sent_known_[what] = true;
    }
    void draw_range(std::size_t first, std::size_t count) {
        if (run_count_ != 0 && first == run_first_ + run_count_) {
            run_count_ += count;
            return;
        }
        finish_run();
        run_first_ = first;
        run_count_ = count;
    }
    void finish_run() {
        if (run_count_ == 0) return;
        gl_.DrawArrays(GL_TRIANGLES, static_cast<GLint>(run_first_), static_cast<GLsizei>(run_count_));
        run_count_ = 0;
    }
    void submit();
    void show(GLuint texture, float uv_max_x, float uv_max_y, bool interpolated = false);
    void finish_flip();
    void copy_shown_to_vram(RenderTarget *shown);
    bool present_interpolated(RenderTarget &shown, const float uv_max[2]);
    [[nodiscard]] float phase_at(std::chrono::steady_clock::time_point when) const;
    void show_between(float phase);
    void show_final();
    void flush_pictures();
    void ensure_slot(Slot &slot, GLsizei w, GLsizei h);
    void render_between(const RenderTarget &shown, const std::vector<TapeEntry> &now,
                        const std::vector<TapeEntry> &before, const Slot &before_slot, float t);
    void draw_batch();
    bool ensure_smaa(GLsizei w, GLsizei h);
    void drop_smaa_targets();
    void apply_smaa(RenderTarget &rt);
    bool shadow_effect(const DrawSetup &setup, const GpuVertex *vertices, std::size_t count);
    bool size_hud();
    [[nodiscard]] bool shown_target(std::uint32_t address) const { return hud_.is_shown(address); }
    void read_back();
    RenderTarget &target_for(std::uint32_t address, std::uint32_t stride, std::uint32_t format,
                             std::uint32_t needed_height);
    RenderTarget *find_target(std::uint32_t vram_offset, bool drawn_only);
    void allocate(RenderTarget &rt, std::uint32_t height);
    GLuint texture_for(const gpu::Ge &ge, float uv_xform[4]);
    void upload_rect(RenderTarget &rt, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h);
    void copy_to_ram(RenderTarget &from, std::uint32_t src, std::uint32_t sx, std::uint32_t sy, std::uint32_t dst,
                     std::uint32_t dst_stride, std::uint32_t dx, std::uint32_t dy, std::uint32_t width, std::uint32_t height);
    GLuint compile(const char *vertex, const char *fragment);
    // Where a program keeps a uniform, asked of the driver once: the shadows alone set some sixty of them in every picture. The
    // names are literals, so the pointer is enough to tell them apart.
    GLint uniform(GLuint program, const char *name) {
        auto &places = uniforms_[program];
        for (const auto &[known, place] : places) {
            if (known == name) return place;
        }
        const GLint place = gl_.GetUniformLocation(program, name);
        places.emplace_back(name, place);
        return place;
    }
    std::unordered_map<GLuint, std::vector<std::pair<const char *, GLint>>> uniforms_;
    void set_texture_params(bool linear, bool clamp_s, bool clamp_t, bool mips = false, bool strict_nearest = false);
    // Texture packs (frontend/texture_replacer.hpp): the image for the current texture, putting a decoded image on the
    // GPU, and keeping pack images within their memory budget.
    void look_up_pack(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, CachedTexture &t);
    void upload_pack_image(CachedTexture &t, const std::string &name, const textures::Image &image);
    void use_pack_image(CachedTexture &t, const std::string &name);
    void release_texture(CachedTexture &t);
    void drop_textures();
    void trim_pack_memory();
    // Debugging: MHF_GL_DUMP=<folder> writes every MHF_GL_DUMP_EVERY-th (default 60) presented frame as a PPM image,
    // starting at presented frame MHF_GL_DUMP_FROM (default 0).
    void dump_window(int w, int h);
    void draw_overlay();
    void draw_fps(int window_w, int window_h);
    void draw_over(GLuint texture, float alpha);

    SDL_Window *window_;
    SDL_GLContext context_{};
#if defined(__ANDROID__)
    void *bound_surface_{}; // the window's surface the context was last made current with
    // Whether the app is in the background, from the thread that handles events, and whether it has just come back.
    std::atomic<bool> in_background_{false}, came_back_{false};
    static bool SDLCALL watch_app(void *self, SDL_Event *event) {
        auto *const backend = static_cast<GlBackend *>(self);
        if (event->type == SDL_EVENT_WILL_ENTER_BACKGROUND) backend->in_background_ = true;
        if (event->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
            backend->came_back_ = true;
            backend->in_background_ = false;
        }
        return true;
    }
#endif
    int scale_;
    psprecomp::GuestMemory &memory_;
    LiveSettings own_live_;
    LiveSettings *live_;
    OverlayImage *overlay_ = nullptr;
    // The blurred background of the in-game menu (made once per menu, from the picture the game was paused on).
    static constexpr GLsizei kBlurW = 320, kBlurH = 180;
    GLuint blur_program_{}, blur_texture_[2]{}, blur_fbo_[2]{};
    GLint blur_uv_off_{}, blur_uv_scale_{}, blur_tex_{}, blur_dir_{}, blur_dim_{};
    GLuint blur_source_{}; // the picture the blur was made from
    bool blur_ready_ = false;
    bool redraw_only_ = false; // show() draws the same picture again (tick with nothing new): the blur can be kept
    GLuint last_texture_{}; // the picture shown last, kept on screen while the game is paused behind an overlay
    float last_uv_[2] = {1.0f, 1.0f};
    // HUD size and widescreen (LiveSettings::hud_size, wide_aspect): where the 2D goes, shared with the Vulkan renderer
    // (hud_layout.hpp), and the shape the picture being shown is drawn at: stretched when it holds 3D, 480:272
    // otherwise (menus, movies, loading).
    HudLayout hud_;
    float picture_aspect_ = 480.0f / 272.0f;
    std::chrono::steady_clock::time_point last_show_{};
    GLuint overlay_program_{}, overlay_texture_{};
    GLint overlay_tex_{}, overlay_alpha_{}, overlay_uv_max_{};
    std::uint64_t overlay_generation_{~0ull};
    bool overlay_visible_{};
    std::uint64_t overlay_shown_at_{}; // SDL ticks (ms) when it appeared, for the fade-in
    // The fps counter: its figure, and its picture, drawn again when the figure or the window's size changes.
    FpsCounter fps_;
    std::unique_ptr<overlay::Painter> fps_painter_;
    std::vector<std::uint32_t> fps_pixels_;
    GLuint fps_texture_{};
    int fps_drawn_{-1}, fps_w_{}, fps_h_{};
    float fps_scale_{};
    Gl gl_;
    // Batches wait here and are sent to the GPU together (submit): one upload of vertices for many of them, where one for
    // each took most of a phone's frame. What changes a texture or a target they draw with, or reads what they draw, sends
    // them first.
    struct PendingDraw {
        DrawSetup setup;
        std::uint32_t first{}, count{}; // of pending_vertices_
        bool effect{};                  // drawn without writing the depth (shadow_effect)
    };
    static constexpr std::size_t kPendingVertices = 1u << 17u; // sent by then, for a game that draws and never flips
    std::vector<PendingDraw> pending_;
    std::vector<GpuVertex> pending_vertices_;

    GLuint draw_program_{}, present_program_{}, vao_{}, vbo_{}, empty_vao_{};
    struct {
        GLint target, uv_xform, tex_enable, tex_func, tex_rgba, tex_double, env, clear, fog_enable, fog_color,
            alpha_func, alpha_ref, alpha_mask, zrange_enable, zrange, tex;
    } u_{};
    GLint present_uv_max_{}, present_tex_{};

    // SMAA 1x anti-aliasing (third_party/smaa, smaa_shaders.hpp): lazily initialized on first use when LiveSettings::smaa
    // is enabled. Runs on the visible 480x272*scale region of the 3D scene before 2D HUD draws.
    GLuint smaa_edge_prog_{}, smaa_weight_prog_{}, smaa_blend_prog_{};
    GLint smaa_edge_metrics_{-1}, smaa_edge_color_{-1};
    GLint smaa_weight_metrics_{-1}, smaa_weight_edges_{-1}, smaa_weight_area_{-1}, smaa_weight_search_{-1};
    GLint smaa_blend_metrics_{-1}, smaa_blend_color_{-1}, smaa_blend_weights_{-1};
    GLuint smaa_area_tex_{}, smaa_search_tex_{};
    GLuint smaa_color_fbo_{}, smaa_color_tex_{};
    GLuint smaa_edges_fbo_{}, smaa_edges_tex_{};
    GLuint smaa_blend_fbo_{}, smaa_blend_tex_{};
    GLuint smaa_out_fbo_{}, smaa_out_tex_{};
    GLsizei smaa_w_{}, smaa_h_{};
    bool smaa_ready_{}, smaa_failed_{};
    std::uint32_t smaa_scene_address_{};
    std::uint64_t smaa_scene_frame_{}, smaa_done_frame_{};

    std::map<std::uint32_t, RenderTarget> targets_; // by VRAM offset
    RenderTarget *current_{};
    std::unordered_map<std::uint64_t, CachedTexture> textures_;
    // A 4-bit or 8-bit texture drawn with several palettes has an entry in textures_ for each (Portable 3rd draws its
    // villages' people and walls so: decoded again at every change, they cost more than the rest of the drawing). Their
    // keys, by the texture's own; one whose palette changes all the time keeps only the last few.
    std::unordered_map<std::uint64_t, std::vector<std::uint64_t>> palettes_;
    static constexpr std::size_t kPalettesKept = 16;
    void keep_palette(std::uint64_t texture, std::uint64_t key);
    std::unique_ptr<textures::Replacer> replacer_; // the player's pack, the built-in textures and their loader
    // HD text (hd_text.hpp): the pages the game draws its text from, drawn again at font_glyphs::kScale times their
    // size. Each page has a texture of its own, kept and updated where the game's page changed (a menu or a dialog adds
    // letters every frame or so; drawing and uploading the whole page each time cost a third of a frame).
    std::unique_ptr<HdText> hd_text_;
    std::map<std::uint32_t, GLuint> hd_textures_; // by the page's guest address
    GLuint draw_hd_text(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info);
    bool pack_on_ = false;                     // drawing it (the player can turn it off in the menu)
    bool pack_mips_ = false;                   // its images get mip levels made here (the player's Mipmaps choice)
    std::size_t pack_bytes_ = 0, pack_budget_ = std::size_t(1024) << 20; // pack images on the GPU, and their limit
    // Pack images on the GPU, one texture (with its mip levels) per image, shared by every cached texture drawn with it:
    // the game putting another texture at an address and back, or two keys naming one image, do not upload it again
    // (ibonplix's idea in pull request #39).
    struct PackImage {
        GLuint texture{};
        std::size_t bytes{};
        std::uint64_t last_use{};
    };
    std::unordered_map<std::string, PackImage> pack_images_;
    std::uint64_t pack_reused_ = 0;
    std::uint16_t *seen_v_ = nullptr;          // the lowest through-mode row drawn of the bound texture (packs)
    // Pack images put on the GPU this flip: a scene arriving with dozens of them spreads them over a few flips instead
    // of holding one up (each is an upload and its mip levels).
    static constexpr unsigned kPackUploadsPerFlip = 6;
    static constexpr GLenum kAstc4x4 = 0x93B0; // GL_COMPRESSED_RGBA_ASTC_4x4_KHR
    bool astc_ = false;                        // the graphics card reads ASTC, and the pack's images are kept in it
    // Mip levels are made only of images kept in RGBA.
    [[nodiscard]] bool pack_astc(const std::string &name) const { return astc_ && !pack_mips_ && !name.starts_with(textures::kBuiltinImage); }
    unsigned pack_uploads_ = 0;
    std::uint64_t pack_replaced_ = 0;
    // Textures replaced by new content while a recorded batch (frame interpolation) may still draw with them; they
    // are deleted a few flips later.
    std::vector<std::pair<std::uint64_t, GLuint>> retired_textures_;
    GLuint copy_texture_{}, copy_fbo_{};               // for sampling the target being drawn
    std::uint32_t copy_width_{}, copy_height_{};
    GLuint upload_texture_{};                          // CPU pixels on their way to a target or the screen
    GLuint display_texture_{};
    // The shown picture on its way back to guest VRAM (copy_shown_to_vram): a 480x272 target and a pixel buffer read one
    // flip later.
    GLuint readback_texture_{}, readback_fbo_{}, readback_pbo_{};
    struct PendingReadback {
        bool active{};
        GLsync fence{};
        std::uint32_t address{}, stride{}, format{}, width{}, height{};
    } pending_readback_;
    std::vector<std::uint32_t> pixels_;

    DrawKey state_key_{};
    DrawSetup setup_{}; // of the batch being collected

    // Frame interpolation (enhancement, off by default). The game flips at 30 fps and the output runs at
    // `factor_` times that: every flip is followed by factor_ - 1 pictures between it and the next one, each made by
    // drawing the flip's batches again through a camera between the two flips (3D), with things that moved on their
    // own placed between their two positions. Pictures are shown at even intervals on a timer the GE worker honours
    // only while it has no display list to run, and `picture_rate_` lowers `factor_` where they would still slow the game
    // down; a flip is shown (factor_ - 1)/factor_ of a frame late.
    int factor_ = 1;
    bool interpolate_ = false;
    PictureRate picture_rate_; // holds the rate the player chose
    int next_factor_ = 0;      // what it says from the next flip on; 0: no change
    std::vector<TapeEntry> tape_;           // batches since the last flip
    std::vector<TapeEntry> previous_;       // the last flip's batches that drew to the picture it showed
    std::vector<Camera> cameras_;           // cameras used since the last flip (Origin::camera indexes them)
    std::vector<Camera> previous_cameras_;  // the last flip's
    std::uint16_t camera_{kNoCamera};       // the last one found
    std::uint64_t camera_generation_{};     // Ge::camera_generation() when it was found
    std::unordered_map<std::uint32_t, std::uint32_t> draw_uses_; // drawing commands per vertex address since the flip
    // The second design of frame interpolation (frame_matching.hpp): the draws of the flip being drawn and of the one
    // before, and how they match (MHF_INTERP_V2_LOG=1 reports it).
    float world_scale_ = 1.0f; // LiveSettings::world_scale: the draws and points kept for interpolation are in centimetres
    std::vector<interpolation::DrawSummary> recording_, summaries_before_;
    interpolation::Matcher matcher_;
    interpolation::CutThresholds cut_thresholds_ = [] {
        interpolation::CutThresholds t;
        t.diagnose = std::getenv("MHF_INTERP_V2_LOG") != nullptr; // the log tells whether the camera follows the crowd
        return t;
    }();
    void match_v2(std::uint32_t shown);
    // Interpolation v2 (the default; MHF_INTERP_V1=1 goes back to placing the recorded points again for every batch):
    // the batch's triangles before clipping, the viewports of the draws,
    // and for the flip being shown: the previous flip's draws, how they match, the camera's motion, and per draw of
    // this flip its partner in the previous one (-1 none).
    const bool v2_enabled_ = std::getenv("MHF_INTERP_V1") == nullptr;
    std::vector<RawTriangle> raw_batch_;
    std::vector<RawRun> raw_runs_;
    bool raw_complete_ = true;
    std::uint32_t draw_triangles_ = 0; // of the draw going on
    std::uint64_t draw_serial_ = 0, prepared_serial_ = ~0ull;
    // Where each recorded vertex came from (Origin) is for the first design's placing again: with v2, only the 2D
    // batches and the 3D ones v2 cannot make again need it.
    bool needs_origins() const { return interpolate_ && (!v2_enabled_ || through_ || !raw_complete_); }
    void raw_incomplete() {
        if (!raw_complete_) return;
        raw_complete_ = false;
        if (interpolate_ && v2_enabled_) batch_origins_.resize(batch_.size()); // drawn where they were recorded
    }
    std::vector<std::array<float, 8>> recording_viewports_, viewports_now_;
    std::vector<interpolation::DrawSummary> v2_older_;
    std::vector<std::int32_t> v2_older_of_;
    interpolation::RigidMotion v2_camera_;
    bool v2_ready_ = false; // the flip being shown matched the one before, without a cut
    // What of each draw's transform does not depend on the moment, worked out once a flip (prepare_v2): a point in
    // the world goes back to the model (back), then to eye space at the moment (blended from older_eye to own, kept
    // at own, or following the camera), then through the projection. Fixed draws keep the transform they were drawn
    // with.
    struct V2Draw {
        enum Kind : std::uint8_t { kFixed, kStill, kBlend, kFollow } kind = kFixed;
        interpolation::Matrix fixed, older_eye, own, back, projection_old, projection_new;
        // An animated (skinned) draw whose partner drew as many triangles: each point is blended between where it was
        // in the model then (back_old) and now, its triangles found again by their order in the draw.
        bool deform = false;
        std::size_t old_first = 0, new_first = 0;
        interpolation::Matrix back_old;
        // A pair whose eye transform moved rigidly (scenery that stood still while the camera moved, or a piece that
        // moved as one): it follows its own motion's arc, so a wrong camera vote cannot pull it off its path.
        bool rigid = false;
        interpolation::RigidMotion motion;
    };
    // A share of a batch's triangles, placed by one thread into its own vertices.
    struct V2Chunk {
        std::size_t batch, from, to;
    };
    bool v2_prepared_ = false;
    std::vector<V2Draw> v2_draws_;
    std::vector<std::uint32_t> v2_needed_; // the draws the shown picture's 3D batches come from
    // Each needed draw's motion in eye space (newer times older's inverse), as a key, and how many objects moved alike:
    // scenery that stood still all moved as the camera did, a monster or a hunter moved its own way.
    std::vector<std::uint64_t> v2_motion_key_;
    std::vector<std::uint64_t> v2_object_;
    KeyCounts v2_key_draws_[2]; // how many eligible skinned draws of each key: this flip's, the one before's
    KeyCounts v2_objects_, v2_motion_count_;
    std::vector<V2Chunk> v2_chunks_;
    std::vector<std::size_t> v2_first_chunk_; // per batch
    std::vector<std::vector<GpuVertex>> v2_chunk_out_;
    std::vector<std::size_t> v2_chunk_at_; // where each share's vertices go in staging_
    Crew crew_;
    std::vector<interpolation::Matrix> v2_transforms_; // per draw: world point to clip space at the picture's moment
    void prepare_v2(const std::vector<TapeEntry> &now, const std::vector<TapeEntry> &before);
    // The triangles of the previous flip in drawing order, and per draw of either flip where its triangles start and
    // how many there are; per batch of this flip, the order of its first triangle.
    std::vector<const RawTriangle *> v2_old_tris_;
    std::vector<const RawTriangle *> v2_new_tris_; // the shown flip's 3D triangles in the same order as v2_new_first_ counts
    std::vector<std::size_t> v2_old_first_, v2_old_count_, v2_new_first_, v2_new_count_, v2_batch_ordinal_;
    std::vector<interpolation::Matrix> v2_view_t_; // per deforming draw: eye space to clip space at the moment
    float v2_t_ = 1.0f;
    void prepare_v2_draw(std::uint32_t n);
    [[nodiscard]] bool same_points(const V2Draw &d, std::size_t count) const;
    void turn_about(V2Draw &out, const interpolation::DrawSummary &now, const interpolation::DrawSummary &then,
                    std::size_t count) const;
    void place_v2(std::size_t batch, const TapeEntry &entry, std::size_t from, std::size_t to, std::vector<GpuVertex> &out) const;
    std::uint32_t draw_use_{};              // of the current drawing command: tells repeated draws of a model apart
    struct PointSlot {
        std::uint64_t key{};
        const float *position{};
    };
    std::vector<PointSlot> point_table_; // scratch: the previous flip's points by key (open addressing, reused)
    std::set<std::uint32_t> touched_;       // render targets written by something other than batches (copies)
    bool previous_valid_ = false;
    Slot slots_[2];
    int fill_slot_ = 0;
    RenderTarget scratch_;                  // where in-between pictures are drawn
    // The flip being shown: what later pictures are made from.
    struct {
        const std::vector<TapeEntry> *now{}; // this flip's batches: previous_ once the flip has been recorded
        std::vector<TapeEntry> before;
        std::vector<Camera> cameras;        // of `now`
        std::vector<Camera> cameras_before; // the camera of `before` each one continues (or the same one)
        std::vector<int> partner;           // per batch of `now`: the 2D batch of `before` it continues, or -1
        std::vector<std::uint32_t> sampled; // the render targets its batches read as textures (reflections, effects)
        std::uint32_t address{}, width{}, height{}, stride{}, format{};
        int before_slot{};
        GLuint final_texture{};
        shadow::Pass shadow; // the shadows of this flip's picture, for the in-between ones
        float uv_max[2]{1, 1};
        float aspect = 480.0f / 272.0f; // the shape its pictures are shown at (widescreen)
    } flip_;
    // The flip being shown, in time: in-between pictures go out as often as the drawing thread can, at most one per
    // step (the chosen rate), each one placed where things are at the moment it is drawn; there is no fixed slot a
    // late picture could miss, so the output rate is free between the game's 30 and the chosen one.
    struct {
        bool active{};
        std::chrono::steady_clock::time_point start{}, next_due{};
        std::chrono::steady_clock::duration interval{}, step{};
    } pacing_;
    // In-between pictures also go out in the middle of a display list, or a long one would hide the moments of several:
    // as many per flip as leave the drawing thread some time with nothing to do (pace_mid_list).
    int mid_list_{}, mid_list_most_{};      // this flip's so far, and at most
    int mid_list_hold_{}, mid_list_penalty_{30}; // flips to wait before trying one more; what that is after the next late flip
    int mid_list_calm_{};                   // flips since it was last lowered
    int mid_list_late_{};                   // how many flips came late lately
    std::chrono::steady_clock::duration spare_usual_{}; // spare_, averaged over the last flips
    std::chrono::steady_clock::duration spare_{};         // since the last flip
    std::chrono::steady_clock::duration mid_list_time_{}; // Backend::tick_time
    std::chrono::steady_clock::time_point mid_list_flip_{};
    void tick_mid_list();
    void pace_mid_list();
    std::uint64_t log_shown_{};                       // shown_ at the last log line
    std::chrono::steady_clock::time_point log_time_{}; // and when
    // In-between pictures are built in one buffer, uploaded once, and drawn batch by batch from ranges of it.
    std::vector<GpuVertex> staging_;
    struct Range {
        std::size_t first{}, count{};
    };
    std::vector<Range> ranges_;
    // What an in-between picture costs the drawing thread (MHF_INTERP_LOG=1): calculating the vertices, uploading them,
    // setting the state of each batch, and the draw calls.
    struct PictureCost {
        std::uint64_t pictures{}, batches{}, vertices{}, shows{};
        double calc_us{}, upload_us{}, state_us{}, draw_us{};
        double show_us{}, swap_us{}; // putting a picture on the window, and the buffer swap inside it (waits for the GPU)
    } cost_;
    // Whether each draw is taken as an effect (1; 2: worked out) for the in-between pictures of flip between_flip_: they draw the same
    // batches, so it holds for all of them.
    std::vector<std::uint8_t> between_checks_;
    std::uint64_t between_flip_ = 0, between_checks_flip_ = ~std::uint64_t{0};
    std::chrono::steady_clock::time_point last_flip_{};
    std::uint64_t shown_{1};                // pictures put on screen
    FramePacingTotals pacing_totals_;
    bool have_state_{};
    bool through_{};
    float tex_width_{1}, tex_height_{1};
    Backdrop tex_backdrop_{}; // what texture_for() gave
    bool tex_mips_ = false;          // the texture texture_for() gave is a pack image (texture_mips)
    float anisotropy_ = 1.0f;        // the most anisotropic filtering the GPU offers, up to 16 (1: none, it lacks it)
    std::uint8_t tex_filter_ = 0;    // and its pack [filtering]
    bool tex_hd_text_ = false;       // and whether it is an HD text texture (kHdTextImage or kBuiltinImage)
    float tex_holes_{-1.0f};         // the share of transparent texels of the texture texture_for() gave
    float shadow_texture_holes_{-1.0f}; // the same for the draw being captured
    std::uint64_t tex_hash_{}, shadow_texture_hash_{}; // the game's texture, as the content hash the cache keys it by
    int tex_zone_{-1}, shadow_texture_zone_{-1}; // the zone of the texture texture_for() gave; of the draw being captured
    std::vector<GpuVertex> batch_;
    std::vector<Origin> batch_origins_; // frame interpolation: one per vertex of batch_
    // Projected shadows: what they are is worked out by shadow::Planner (LiveSettings says what the player can change); the
    // GL resources to draw them are here. Two maps: the picture being drawn must not overwrite the one the in-between
    // pictures of the last flip use.
    std::unique_ptr<shadow::Planner> shadow_;
    std::vector<KeptRange> shadow_calls_; // scratch of draw_shadow_map
    bool shadow_tried_{}, shadow_ready_{};
    GLuint shadow_facing_program_{}, shadow_facing_vao_[2]{}, shadow_facing_vbo_[2]{};
    GLsizei shadow_w_{}, shadow_h_{};
    GLuint shadow_map_program_{}, shadow_factor_program_{}, shadow_apply_program_{}, shadow_vao_{},
        shadow_vbo_{}, shadow_fbo_[shadow::kMaps]{}, shadow_depth_[shadow::kMaps]{}, shadow_color_[shadow::kMaps]{}, shadow_factor_fbo_{}, shadow_factor_tex_{};
    // How much see-through effects cover each pixel of the scene this frame (see shadow_mask_effect), and the frame it was
    // drawn for. The in-between pictures of frame interpolation use their flip's: one of their own, made of particles moved to a
    // moment of their own (the ash of the volcano's zone 6), came out different from picture to picture, and the shadows
    // came and went.
    GLuint shadow_mask_fbo_{}, shadow_mask_tex_{}, shadow_mask_depth_{};
    GLsizei shadow_mask_w_{}, shadow_mask_h_{};
    std::uint64_t shadow_mask_frame_{};
    void shadow_mask_effect(RenderTarget &rt, GLint first, GLsizei count, const shadow::MaskUse &use);
    GLuint shadow_seen_fbo_{}, shadow_seen_depth_{}, shadow_seen_color_{};
    std::vector<std::uint32_t> v2_scene_votes_; // the draws that say how the ground moved in an in-between picture
    GLuint shadow_player_fbo_{}, shadow_player_depth_{}, shadow_player_color_{};
    std::uint64_t frame_{1};

    std::uint32_t draw_layer_ = 0, batch_layer_ = 0; // the layer of the draw under way, and of the batch's draws
    // The sharpness gauge on the game's blade (sharpness_blade.hpp, LiveSettings::sharpness_left). The size of each
    // texture as it went to the GPU (the game's own and the packs' images), the blade's columns as last measured in its
    // texture, and the pieces to draw over the blade once its batch is sent (with their own state: see sharpness_overlay).
    void sharpness_overlay(const HudLayout::Box &box);
    std::unordered_map<GLuint, std::array<int, 2>> texture_sizes_;
    struct BladeTexels {
        GLuint texture{};
        std::array<int, 4> rect{}; // the sprite's texels: x, y, width, height
        std::optional<std::array<float, 2>> columns; // the blade's, as fractions of the texture's width (blade_columns)
    };
    std::optional<BladeTexels> blade_texels_;
    std::vector<GpuVertex> sharpness_vertices_;
    DrawSetup sharpness_setup_;
    bool sharpness_pass_ = false; // drawing those pieces: they are placed already
};

bool GlBackend::init() {
    context_ = SDL_GL_CreateContext(window_);
    if (context_ == nullptr) {
        std::fprintf(stderr, "[gl] cannot create an OpenGL 3.3 context: %s\n", SDL_GetError());
        return false;
    }
    SDL_GL_MakeCurrent(window_, context_);
#if defined(__ANDROID__)
    bound_surface_ = SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_ANDROID_SURFACE_POINTER, nullptr);
    SDL_AddEventWatch(&GlBackend::watch_app, this);
#endif
    SDL_GL_SetSwapInterval(0); // pacing comes from the emulated vblank
    if (!gl_.load()) return false;
    std::fprintf(stderr, "[gl] %s, %s, internal resolution %dx%d\n",
                 reinterpret_cast<const char *>(gl_.GetString(GL_RENDERER)),
                 reinterpret_cast<const char *>(gl_.GetString(GL_VERSION)), 480 * scale_, 272 * scale_);
    // Anisotropic filtering (core in OpenGL 4.6, an extension everywhere else): pack images seen at a slant, such as the
    // ground, stay sharp instead of blurring into their smaller mip levels. Up to 16x, as PPSSPP, or what the player chose.
    {
        GLint count = 0;
        gl_.GetIntegerv(GL_NUM_EXTENSIONS, &count);
        bool found = false;
        for (GLint i = 0; i < count && !found; ++i) {
            const auto *name = reinterpret_cast<const char *>(gl_.GetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
            found = name != nullptr && (std::strcmp(name, "GL_ARB_texture_filter_anisotropic") == 0 ||
                                        std::strcmp(name, "GL_EXT_texture_filter_anisotropic") == 0);
        }
        if (found) {
            GLfloat most = 1.0f;
            gl_.GetFloatv(kGlMaxTextureMaxAnisotropy, &most);
            anisotropy_ = std::clamp(most, 1.0f, 16.0f);
        }
        while (gl_.GetError() != GL_NO_ERROR) {
        }
        pack_mips_ = live_->texture_pack_mipmaps.load() || std::getenv("MHF_TEXTURE_PACK_MIPMAPS") != nullptr;
        std::fprintf(stderr, "[gl] anisotropic filtering %gx (up to %gx), texture pack mipmaps %s\n",
                     static_cast<double>(std::clamp(static_cast<float>(live_->texture_pack_anisotropy.load()), 1.0f, anisotropy_)),
                     static_cast<double>(anisotropy_), pack_mips_ ? "made" : "the pack's own");
    }
    draw_program_ = compile(kDrawVertex, kDrawFragment);
    present_program_ = compile(kPresentVertex, kPresentFragment);
    overlay_program_ = compile(kPresentVertex, kOverlayFragment);
    blur_program_ = compile(kBlurVertex, kBlurFragment);
    if (draw_program_ == 0 || present_program_ == 0 || overlay_program_ == 0 || blur_program_ == 0) return false;
    blur_uv_off_ = uniform(blur_program_, "u_uv_off");
    blur_uv_scale_ = uniform(blur_program_, "u_uv_scale");
    blur_tex_ = uniform(blur_program_, "u_tex");
    blur_dir_ = uniform(blur_program_, "u_dir");
    blur_dim_ = uniform(blur_program_, "u_dim");
    overlay_tex_ = uniform(overlay_program_, "u_tex");
    overlay_alpha_ = uniform(overlay_program_, "u_alpha");
    overlay_uv_max_ = uniform(overlay_program_, "u_uv_max");
    gl_.GenTextures(1, &overlay_texture_);
    gl_.GenTextures(1, &fps_texture_);
    u_.target = uniform(draw_program_, "u_target");
    u_.uv_xform = uniform(draw_program_, "u_uv_xform");
    u_.tex_enable = uniform(draw_program_, "u_tex_enable");
    u_.tex_func = uniform(draw_program_, "u_tex_func");
    u_.tex_rgba = uniform(draw_program_, "u_tex_rgba");
    u_.tex_double = uniform(draw_program_, "u_tex_double");
    u_.env = uniform(draw_program_, "u_env");
    u_.clear = uniform(draw_program_, "u_clear");
    u_.fog_enable = uniform(draw_program_, "u_fog_enable");
    u_.fog_color = uniform(draw_program_, "u_fog_color");
    u_.alpha_func = uniform(draw_program_, "u_alpha_func");
    u_.alpha_ref = uniform(draw_program_, "u_alpha_ref");
    u_.alpha_mask = uniform(draw_program_, "u_alpha_mask");
    u_.zrange_enable = uniform(draw_program_, "u_zrange_enable");
    u_.zrange = uniform(draw_program_, "u_zrange");
    u_.tex = uniform(draw_program_, "u_tex");
    present_uv_max_ = uniform(present_program_, "u_uv_max");
    present_tex_ = uniform(present_program_, "u_tex");

    gl_.GenVertexArrays(1, &vao_);
    gl_.GenVertexArrays(1, &empty_vao_);
    gl_.GenBuffers(1, &vbo_);
    gl_.BindVertexArray(vao_);
    gl_.BindBuffer(GL_ARRAY_BUFFER, vbo_);
    const auto stride = static_cast<GLsizei>(sizeof(GpuVertex));
    gl_.VertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(offsetof(GpuVertex, x)));
    gl_.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(offsetof(GpuVertex, u)));
    gl_.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, reinterpret_cast<void *>(offsetof(GpuVertex, color)));
    gl_.VertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, reinterpret_cast<void *>(offsetof(GpuVertex, spec)));
    gl_.VertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, stride, reinterpret_cast<void *>(offsetof(GpuVertex, fog)));
    for (GLuint i = 0; i < 5; ++i) gl_.EnableVertexAttribArray(i);

    GLuint textures[4];
    gl_.GenTextures(4, textures);
    copy_texture_ = textures[0];
    upload_texture_ = textures[1];
    display_texture_ = textures[2];
    gl_.GenFramebuffers(1, &copy_fbo_);
#if !defined(MHF_GLES)
    gl_.Enable(GL_DEPTH_CLAMP); // OpenGL ES has none
#endif
    gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl_.UseProgram(draw_program_);
    gl_.Uniform1i(u_.tex, 0);
    batch_.reserve(65536);
    return true;
}

GLuint GlBackend::compile(const char *vertex, const char *fragment) {
    auto stage = [&](GLenum type, const char *source) -> GLuint {
        const GLuint s = gl_.CreateShader(type);
#if defined(MHF_GLES)
        const std::string es = gles_shader(source);
        source = es.c_str();
#endif
        gl_.ShaderSource(s, 1, &source, nullptr);
        gl_.CompileShader(s);
        GLint ok = 0;
        gl_.GetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048];
            gl_.GetShaderInfoLog(s, sizeof log, nullptr, log);
            std::fprintf(stderr, "[gl] shader error: %s\n", log);
            return 0;
        }
        return s;
    };
    const GLuint vs = stage(GL_VERTEX_SHADER, vertex), fs = stage(GL_FRAGMENT_SHADER, fragment);
    if (vs == 0 || fs == 0) return 0;
    const GLuint p = gl_.CreateProgram();
    uniforms_.erase(p); // a deleted program's number comes back
    gl_.AttachShader(p, vs);
    gl_.AttachShader(p, fs);
    gl_.LinkProgram(p);
    GLint ok = 0;
    gl_.GetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[2048];
        gl_.GetProgramInfoLog(p, sizeof log, nullptr, log);
        std::fprintf(stderr, "[gl] link error: %s\n", log);
        return 0;
    }
    return p;
}

// An RGBA8 pixel read from a render target, written in the target's own format (2 or 4 bytes).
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

// ---------------------------------------------------------------- render targets

void GlBackend::allocate(RenderTarget &rt, std::uint32_t height) {
    submit();
    const GLsizei w = static_cast<GLsizei>(rt.width) * scale_, h = static_cast<GLsizei>(height) * scale_;
    GLuint color = 0, depth = 0, fbo = 0;
    gl_.GenTextures(1, &color);
    gl_.BindTexture(GL_TEXTURE_2D, color);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    set_texture_params(true, true, true);
    // The depth is a texture (not a renderbuffer) so that the projected shadows can read it.
    gl_.GenTextures(1, &depth);
    gl_.BindTexture(GL_TEXTURE_2D, depth);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, w, h, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
    set_texture_params(false, true, true);
    gl_.GenFramebuffers(1, &fbo);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, fbo);
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.DepthMask(GL_TRUE);
    gl_.ClearColor(0, 0, 0, 0);
    gl_.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (rt.fbo != 0) {
        // Keep what was drawn so far when a target grows.
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, rt.fbo);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        const GLsizei old_h = static_cast<GLsizei>(rt.height) * scale_;
        gl_.BlitFramebuffer(0, 0, w, old_h, 0, 0, w, old_h, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        gl_.DeleteFramebuffers(1, &rt.fbo);
        gl_.DeleteTextures(1, &rt.color);
        gl_.DeleteTextures(1, &rt.depth);
    }
    rt.fbo = fbo;
    rt.color = color;
    rt.depth = depth;
    rt.height = height;
}

GlBackend::RenderTarget &GlBackend::target_for(std::uint32_t address, std::uint32_t stride, std::uint32_t format,
                                              std::uint32_t needed_height) {
    stride = std::clamp<std::uint32_t>(stride, 1u, 1024u);
    needed_height = std::clamp<std::uint32_t>(needed_height, 1u, 1024u);
    auto it = targets_.find(address);
    if (it != targets_.end() && (it->second.stride != stride || it->second.format != format)) {
        submit();
        auto &old = it->second;
        gl_.DeleteFramebuffers(1, &old.fbo);
        gl_.DeleteTextures(1, &old.color);
        gl_.DeleteTextures(1, &old.depth);
        targets_.erase(it);
        it = targets_.end();
    }
    if (it == targets_.end()) {
        RenderTarget rt;
        rt.address = address;
        rt.stride = stride;
        rt.width = stride;
        rt.format = format;
        allocate(rt, std::max(needed_height, stride >= 480u ? 272u : std::min(stride, 512u)));
        it = targets_.emplace(address, rt).first;
        // Bound the number of live targets: drop the least recently used ones.
        while (targets_.size() > 48) {
            auto victim = targets_.end();
            for (auto i = targets_.begin(); i != targets_.end(); ++i) {
                if (i != it && (victim == targets_.end() || i->second.last_use < victim->second.last_use)) victim = i;
            }
            if (victim == targets_.end()) break;
            gl_.DeleteFramebuffers(1, &victim->second.fbo);
            gl_.DeleteTextures(1, &victim->second.color);
            gl_.DeleteTextures(1, &victim->second.depth);
            targets_.erase(victim);
        }
    } else if (needed_height > it->second.height) {
        allocate(it->second, needed_height);
    }
    it->second.last_use = frame_;
    return it->second;
}

GlBackend::RenderTarget *GlBackend::find_target(std::uint32_t vram_offset, bool drawn_only) {
    RenderTarget *best = nullptr;
    for (auto &[address, rt] : targets_) {
        if (vram_offset >= rt.address && vram_offset < rt.end() && (!drawn_only || rt.last_draw != 0)) {
            if (best == nullptr || rt.last_draw > best->last_draw) best = &rt;
        }
    }
    return best;
}

// ---------------------------------------------------------------- state

void GlBackend::set_texture_params(bool linear, bool clamp_s, bool clamp_t, bool mips, bool strict_nearest) {
    sent_params_.clear(); // whichever texture this is
    // Texture pack images: mipmapped filtering over the levels the pack gives (one level, as KHD: the full-size image;
    // upload_pack_image sets the last level), with anisotropic filtering unless strict Nearest filtering is active.
    const GLint min_filter = mips
        ? (linear ? GL_LINEAR_MIPMAP_LINEAR : (strict_nearest ? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_LINEAR))
        : (linear ? GL_LINEAR : GL_NEAREST);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_filter);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_s ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_t ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    // The player's level (the menu changes it while playing), up to what the GPU offers.
    const float level = std::clamp(static_cast<float>(live_->texture_pack_anisotropy.load(std::memory_order_relaxed)), 1.0f, anisotropy_);
    if (anisotropy_ > 1.0f) gl_.TexParameterf(GL_TEXTURE_2D, kGlTextureMaxAnisotropy, (mips && !strict_nearest) ? level : 1.0f);
}

// Another entry of a texture drawn with several palettes: past kPalettesKept, the one unused for longest goes.
void GlBackend::keep_palette(std::uint64_t texture, std::uint64_t key) {
    std::vector<std::uint64_t> &keys = palettes_[texture];
    std::erase_if(keys, [&](std::uint64_t k) { return textures_.count(k) == 0; });
    if (keys.size() >= kPalettesKept) {
        const auto oldest = std::min_element(keys.begin(), keys.end(), [&](std::uint64_t a, std::uint64_t b) {
            return textures_.at(a).last_use < textures_.at(b).last_use;
        });
        CachedTexture &old = textures_.at(*oldest);
        if (old.last_use + 1 < frame_) { // all in use: one more
            submit();
            release_texture(old);
            textures_.erase(*oldest);
            keys.erase(oldest);
        }
    }
    keys.push_back(key);
}

GLuint GlBackend::texture_for(const gpu::Ge &ge, float uv_xform[4]) {
    tex_mips_ = false;
    tex_filter_ = 0;
    tex_hd_text_ = false;
    seen_v_ = nullptr;
    replacer_->open_when_made();
    // The player chose the other pack, as below.
    if (replacer_->use_other(live_->other_texture_pack.load(std::memory_order_relaxed)) && pack_on_) {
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
    if (const bool want = env_mips || live_->texture_pack_mipmaps.load(std::memory_order_relaxed);
        pack_on_ && want != pack_mips_) {
        pack_mips_ = want;
        drop_textures();
        std::fprintf(stderr, "[gl] texture pack mipmaps %s\n", pack_mips_ ? "made" : "the pack's own");
    }
    const bool packs_on = pack_on_ || replacer_->builtin() != nullptr; // something may replace this texture
    const auto info = ge.texture_info();
    tex_width_ = static_cast<float>(info.width);
    tex_backdrop_ = Backdrop::none;
    tex_height_ = static_cast<float>(info.height);
    uv_xform[0] = 1.0f;
    uv_xform[1] = 1.0f;
    uv_xform[2] = 0.0f;
    uv_xform[3] = 0.0f;
    const bool indexed = info.format >= 4 && info.format <= 7;
    if (indexed && (info.address & 0x0F000000u) == 0x04000000u && find_target(info.address & 0x001FFFFFu, true) != nullptr) {
        // A palette texture over a framebuffer the GE drew is read from VRAM, which only holds the screen copy (late, and
        // at the PSP's resolution). Named once per address, so an effect that looks wrong can be traced to it.
        thread_local std::set<std::uint32_t> reported; // the drawing thread's (each runtime has its own)
        if (reported.insert(info.address).second) {
            std::fprintf(stderr, "[gl] palette texture read from a drawn framebuffer at %08X (format %u, %ux%u)\n", info.address,
                         info.format, info.width, info.height);
        }
    }
    // A texture inside a framebuffer the GE has drawn: sample the render target itself.
    if ((info.address & 0x0F000000u) == 0x04000000u && !indexed) {
        if (RenderTarget *rt = find_target(info.address & 0x001FFFFFu, true)) {
            const std::uint32_t offset_pixels = ((info.address & 0x001FFFFFu) - rt->address) / rt->bytes_per_pixel();
            const float ox = static_cast<float>(offset_pixels % rt->stride), oy = static_cast<float>(offset_pixels / rt->stride);
            uv_xform[0] = tex_width_ / static_cast<float>(rt->width);
            uv_xform[1] = tex_height_ / static_cast<float>(rt->height);
            uv_xform[2] = ox / static_cast<float>(rt->width);
            uv_xform[3] = oy / static_cast<float>(rt->height);
            if (rt != current_) return rt->color;
            // Reading the target being drawn: sample a copy.
            submit();
            const GLsizei w = static_cast<GLsizei>(rt->width) * scale_, h = static_cast<GLsizei>(rt->height) * scale_;
            gl_.BindTexture(GL_TEXTURE_2D, copy_texture_);
            if (copy_width_ != static_cast<std::uint32_t>(w) || copy_height_ != static_cast<std::uint32_t>(h)) {
                gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                copy_width_ = static_cast<std::uint32_t>(w);
                copy_height_ = static_cast<std::uint32_t>(h);
            }
            gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fbo_);
            gl_.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, copy_texture_, 0);
            gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, rt->fbo);
            gl_.Disable(GL_SCISSOR_TEST);
            gl_.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            gl_.BindFramebuffer(GL_FRAMEBUFFER, rt->fbo);
            return copy_texture_;
        }
    }
    // Decoded textures, cached by parameters and checked against their content once per frame.
    std::uint64_t key = info.address;
    key = key * 1315423911u ^ (static_cast<std::uint64_t>(info.format) << 40u) ^ (static_cast<std::uint64_t>(info.width) << 20u) ^
          info.height ^ (static_cast<std::uint64_t>(info.stride) << 48u) ^ (info.swizzled ? 0x8000000000000000ull : 0u);
    if (indexed) key ^= static_cast<std::uint64_t>(ge.reg(kClutFormat)) * 0x9E3779B97F4A7C15ull;
    // A page of HD text is drawn again in place for each palette (draw_hd_text), so it has one entry.
    const std::uint64_t palette = !hd_text_->is_page(info.address) ? ge.palette_hash() : 0;
    if (palette != 0) {
        const std::uint64_t texture = key;
        key ^= palette * 0xC2B2AE3D27D4EB4Full;
        if (textures_.find(key) == textures_.end()) keep_palette(texture, key);
    }
    CachedTexture &t = textures_[key];
    t.last_use = frame_;
    const bool stale = t.texture == 0 || t.checked_frame != frame_ || (indexed && t.checked_clut != ge.clut_generation());
    if (stale) {
        std::uint64_t texels = 0;
        const std::uint64_t hash = ge.texture_hash(&texels);
        // The palette is in the key: only the bytes can have changed. (A pack's images can go by the rest of the palette's
        // memory too, which is in the hash.)
        const bool changed = palette != 0 && !pack_on_ ? texels != t.texels : hash != t.hash;
        t.checked_frame = frame_;
        t.checked_clut = ge.clut_generation();
        // A 512-tall texture drawn lower than before has another pack key.
        const bool rekey = packs_on && info.height == 512 && t.max_seen_v != t.keyed_max_v;
        // A text page drawn before a glyph sheet arrived: drawn again with it.
        const bool hd_outdated = t.shown == kHdTextImage && hd_text_->outdated(info.address, frame_);
        t.hash = hash;
        t.texels = texels;
        if (t.texture == 0 || changed || rekey || hd_outdated) {
            submit();
            t.holes = -1.0f; // the content changed: counted again below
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
                                                  replacer_->loader()->get(t.pending, t.pending_files, image, pack_astc(t.pending)) != textures::Loader::State::Ready)) {
                    image.reset();
                }
            }
            if (kept) {
            } else if (image) {
                upload_pack_image(t, t.pending, *image);
                replacer_->loader()->forget(t.pending);
                t.pending.clear();
            } else {
                // The game's own texture: until the pack's image is decoded, or for good.
                pixels_.resize(static_cast<std::size_t>(info.width) * info.height);
                ge.decode_texture(pixels_.data());
                if (replacer_->dumping()) replacer_->dump(ge, info, pixels_.data());
                if (const GLuint hd = draw_hd_text(ge, info); hd != 0) {
                    // A text page: its HD page's texture, which stays with the page (as a pack image's does).
                    if (t.shown != kHdTextImage) release_texture(t);
                    t.texture = hd;
                    t.shown = kHdTextImage;
                    t.mips = true;
                } else {
                    if (!t.shown.empty() || interpolate_) release_texture(t); // a pack image's, or one a batch may replay
                    if (t.texture == 0) gl_.GenTextures(1, &t.texture);
                    sent_params_.clear(); // the name may have been another texture's
                    t.mips = false;
                    gl_.BindTexture(GL_TEXTURE_2D, t.texture);
                    gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(info.width), static_cast<GLsizei>(info.height),
                                   0, GL_RGBA, GL_UNSIGNED_BYTE, pixels_.data());
                    texture_sizes_[t.texture] = {static_cast<int>(info.width), static_cast<int>(info.height)};
                    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
                }
            }
        }
    }
    // The pack's image arrived (the loader moves on only when one finished): it takes the game's texture's place.
    if (!t.pending.empty() && packs_on && replacer_->loader()->generation() != t.pending_generation && pack_uploads_ < kPackUploadsPerFlip) {
        t.pending_generation = replacer_->loader()->generation();
        std::shared_ptr<const textures::Image> image;
        const auto state = pack_images_.count(t.pending) != 0 ? textures::Loader::State::Ready : replacer_->loader()->get(t.pending, t.pending_files, image, pack_astc(t.pending));
        if (state == textures::Loader::State::Ready) {
            submit();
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
        const shadow::TextureLook look = shadow_->look_at_texture(ge, info, t.max_seen_v, pixels_);
        t.holes = look.holes;
        t.zone = look.zone;
    }
    tex_holes_ = t.holes;
    tex_hash_ = t.hash;
    tex_zone_ = t.zone;
    return t.texture;
}

// ---------------------------------------------------------------- HD text

// The current texture's page of text drawn at font_glyphs::kScale times its size (hd_text.hpp) into its texture, where
// it changed. 0: not a text page.
GLuint GlBackend::draw_hd_text(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info) {
    const std::uint32_t address = info.address & 0x1FFFFFFFu;
    const auto known = hd_textures_.find(address);
    HdText::Update update;
    const std::filesystem::path *pack_folder = pack_on_ ? &replacer_->pack()->folder() : nullptr;
    if (!hd_text_->draw(ge, info, pixels_, pack_folder, frame_, known == hd_textures_.end(), update)) return 0;
    GLuint &texture = hd_textures_[address];
    if (update.width <= 0 || update.height <= 0) return texture; // the same page
    const HdText::Page &page = *update.page;
    const int hw = page.width * font_glyphs::kScale, hh = page.height * font_glyphs::kScale;
    if (texture == 0) gl_.GenTextures(1, &texture);
    sent_params_.clear(); // the name may have been another texture's
    gl_.BindTexture(GL_TEXTURE_2D, texture);
    if (update.whole) {
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, hw, hh, 0, GL_RGBA, GL_UNSIGNED_BYTE, page.pixels.get());
    } else {
        gl_.PixelStorei(GL_UNPACK_ROW_LENGTH, hw);
        gl_.TexSubImage2D(GL_TEXTURE_2D, 0, update.x, update.y, update.width, update.height, GL_RGBA, GL_UNSIGNED_BYTE,
                          page.pixels.get() + static_cast<std::size_t>(update.y) * static_cast<std::size_t>(hw) + static_cast<std::size_t>(update.x));
        gl_.PixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    }
    gl_.GenerateMipmap(GL_TEXTURE_2D);
    gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000);
    const GLuint drawn = texture;
    // Pages not drawn for a long while (another screen's) give their memory back.
    for (const std::uint32_t gone : hd_text_->trim(frame_, address)) {
        const auto it = hd_textures_.find(gone);
        if (it == hd_textures_.end()) continue;
        if (it->second != 0) {
            if (interpolate_) retired_textures_.emplace_back(frame_, it->second);
            else gl_.DeleteTextures(1, &it->second);
        }
        hd_textures_.erase(it);
    }
    return drawn;
}

// ---------------------------------------------------------------- texture packs

void GlBackend::look_up_pack(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, CachedTexture &t) {
    textures::Replacement found;
    replacer_->look_up(ge, info, t.max_seen_v, pack_on_, found);
    t.pending = std::move(found.image);
    t.pending_files = std::move(found.files);
    t.pending_generation = ~0ull;
    t.filter = found.filter;
    t.uv_scale[0] = found.uv_scale[0];
    t.uv_scale[1] = found.uv_scale[1];
}

// The cached texture lets go of its texture: its own is deleted (or retired, when a recorded batch may replay with it);
// a pack image's stays with the image.
void GlBackend::release_texture(CachedTexture &t) {
    if (t.texture != 0 && t.shown.empty()) {
        if (interpolate_) retired_textures_.emplace_back(frame_, t.texture);
        else gl_.DeleteTextures(1, &t.texture);
    }
    t.texture = 0;
    t.shown.clear();
    t.mips = false;
}

void GlBackend::use_pack_image(CachedTexture &t, const std::string &name) {
    PackImage &image = pack_images_.at(name);
    if (t.shown != name) release_texture(t);
    t.texture = image.texture;
    t.shown = name;
    t.mips = true;
    image.last_use = frame_;
    ++pack_reused_;
}

// Puts a decoded image on the GPU, once, with the mip levels it brings, and draws the cached texture with it.
void GlBackend::upload_pack_image(CachedTexture &t, const std::string &name, const textures::Image &image) {
    if (pack_images_.count(name) == 0) {
        GLuint texture = 0;
        gl_.GenTextures(1, &texture);
        sent_params_.clear(); // the name may have been another texture's
        gl_.BindTexture(GL_TEXTURE_2D, texture);
        gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
        for (std::size_t level = 0; level < image.levels.size(); ++level) {
            const auto w = static_cast<GLsizei>(std::max(1u, image.width >> level)), h = static_cast<GLsizei>(std::max(1u, image.height >> level));
            const auto &data = image.levels[level];
            if (image.astc) {
                gl_.CompressedTexImage2D(GL_TEXTURE_2D, static_cast<GLint>(level), kAstc4x4, w, h, 0, static_cast<GLsizei>(data.size()), data.data());
            } else {
                gl_.TexImage2D(GL_TEXTURE_2D, static_cast<GLint>(level), GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, data.data());
            }
        }
        texture_sizes_[texture] = {static_cast<int>(image.width), static_cast<int>(image.height)};
        // The pack's own mip levels only, as PPSSPP: an image without them is sampled at full size (with anisotropic
        // filtering), sharp at a distance as its author saw it. Packs such as KHD ship a single level. With the player's
        // mipmaps setting (or MHF_TEXTURE_PACK_MIPMAPS=1) the levels are made here instead (softer far away, no shimmer).
        // The built-in images always get them: the HD text is drawn much smaller than its image.
        const bool made = (pack_mips_ || name.starts_with(textures::kBuiltinImage)) && image.levels.size() == 1 && !image.astc;
        if (made) gl_.GenerateMipmap(GL_TEXTURE_2D);
        gl_.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, made ? 1000 : static_cast<GLint>(image.levels.size() - 1));
        const std::size_t bytes = std::size_t(image.width) * image.height * (image.astc ? 1u : 4u) * (made || image.levels.size() > 1 ? 4u : 3u) / 3u;
        pack_images_[name] = PackImage{texture, bytes, frame_};
        pack_bytes_ += bytes;
        ++pack_replaced_;
        ++pack_uploads_;
    }
    use_pack_image(t, name);
    --pack_reused_; // counted as an upload, not a reuse
}

// Every cached texture uploaded again at its next use (the pack was turned on or off).
void GlBackend::drop_textures() {
    submit();
    for (auto &[key, t] : textures_) release_texture(t);
    textures_.clear();
    palettes_.clear();
    for (auto &[name, image] : pack_images_) {
        if (interpolate_) retired_textures_.emplace_back(frame_, image.texture);
        else gl_.DeleteTextures(1, &image.texture);
    }
    pack_images_.clear();
    pack_bytes_ = 0;
    seen_v_ = nullptr;
}

// Pack images go when nothing drew with them for a while, or, past the budget, those drawn least recently (not in this
// flip or the one before); the cached textures drawn with them are made again, as the game's first, when next drawn.
void GlBackend::trim_pack_memory() {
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
        if (interpolate_) retired_textures_.emplace_back(frame_, it->second.texture);
        else gl_.DeleteTextures(1, &it->second.texture);
        pack_images_.erase(it);
        gone.insert(name);
    }
    if (gone.empty()) return;
    for (auto i = textures_.begin(); i != textures_.end();) {
        if (gone.count(i->second.shown) != 0) i = textures_.erase(i);
        else ++i;
    }
}

GLenum blend_factor(std::uint32_t f, bool source_side, std::uint32_t fixed, bool &uses_constant) {
    switch (f) {
    case 0: return source_side ? GL_DST_COLOR : GL_SRC_COLOR;
    case 1: return source_side ? GL_ONE_MINUS_DST_COLOR : GL_ONE_MINUS_SRC_COLOR;
    case 2: return GL_SRC_ALPHA;
    case 3: return GL_ONE_MINUS_SRC_ALPHA;
    case 4: return GL_DST_ALPHA;
    case 5: return GL_ONE_MINUS_DST_ALPHA;
    case 6: return GL_SRC_ALPHA;           // 2 * src alpha: approximated
    case 7: return GL_ONE_MINUS_SRC_ALPHA; // 1 - 2 * src alpha: approximated
    case 8: return GL_DST_ALPHA;
    case 9: return GL_ONE_MINUS_DST_ALPHA;
    default:
        if ((fixed & 0xFFFFFFu) == 0xFFFFFFu) return GL_ONE;
        if ((fixed & 0xFFFFFFu) == 0) return GL_ZERO;
        uses_constant = true;
        return GL_CONSTANT_COLOR;
    }
}

void GlBackend::apply_state(const gpu::Ge &ge) {
    DrawSetup setup;
    setup.key = state_key_;
    const std::uint32_t fb = ge.reg(kFramebufPtr) & 0x1FFFF0u;
    const std::uint32_t stride = ge.reg(kFramebufWidth) & 0x7FCu;
    const std::uint32_t format = ge.reg(kFramebufPixFormat) & 3u;
    const std::uint32_t sy2 = (ge.reg(kScissor2) >> 10u) & 0x3FFu;
    RenderTarget &rt = target_for(fb, stride == 0 ? 512u : stride, format, sy2 + 1u);
    current_ = &rt;
    rt.last_draw = frame_;
    through_ = (ge.reg(kVertexType) & (1u << 23u)) != 0;
    setup.through = through_;
    setup.target = rt.address;

    // Texture (may blit, so before the target is bound).
    const bool clear = (ge.reg(kClearMode) & 1u) != 0;
    const bool textured = !clear && (ge.reg(kTextureMapEnable) & 1u) != 0;
    tex_width_ = tex_height_ = 1.0f;
    tex_backdrop_ = Backdrop::none;
    seen_v_ = nullptr; // untextured draws say nothing of the last texture's rows
    tex_mips_ = false;
    tex_filter_ = 0;
    tex_hd_text_ = false;
    tex_holes_ = -1.0f;
    tex_hash_ = 0;
    tex_zone_ = -1;
    if (textured) {
        gl_.ActiveTexture(GL_TEXTURE0);
        setup.texture = texture_for(ge, setup.uv_xform);
        setup.self_sampled = setup.texture == copy_texture_;
        setup.texture_mips = tex_mips_;
        setup.texture_filter = tex_filter_;
        setup.texture_hd_text = tex_hd_text_;
    }
    shadow_texture_holes_ = tex_holes_;
    shadow_texture_hash_ = tex_hash_;
    shadow_texture_zone_ = tex_zone_;
    shadow_->tags(tex_hash_, textured, setup.haze, setup.listed);
    setup.tex_hash = textured ? tex_hash_ : 0;
    setup.tex_width = tex_width_;
    setup.backdrop = tex_backdrop_;
    setup.tex_height = tex_height_;
    setup_ = setup;
    // Projected shadows: the opaque 3D drawn into the screen's target is the scene; when 2D drawing starts over it (the HUD),
    // the shadows are worked out and multiplied into what was drawn so far. Once per picture.
    if (live_->shadow.load(std::memory_order_relaxed) && !clear && rt.width >= 480u && rt.width <= 512u &&
        rt.height >= 272u && rt.height <= 274u) {
        if (!through_) {
            shadow_->note_scene(ge, rt.address, frame_);
        } else if (shadow_->due(rt.address, frame_)) {
            run_shadow(rt);
        }
    }
    // SMAA 1x anti-aliasing: runs once per 3D frame on the 3D -> 2D boundary (after projected shadows, before 2D HUD/text).
    if (!clear && rt.width >= 480u && rt.width <= 512u && rt.height >= 272u && rt.height <= 274u) {
        if (!through_) {
            smaa_scene_address_ = rt.address;
            smaa_scene_frame_ = frame_;
        } else if (live_->smaa.load(std::memory_order_relaxed) && smaa_scene_frame_ == frame_ &&
                   smaa_done_frame_ != frame_ && smaa_scene_address_ == rt.address) {
            smaa_done_frame_ = frame_;
            apply_smaa(rt);
        }
    }
}

bool GlBackend::shadow_setup() {
    if (shadow_tried_) return shadow_ready_;
    shadow_tried_ = true;
    // The maps are made at the chosen quality (0 low 2048, 1 medium 4096, 2 high 8192); run_shadow resizes them on a change.
    shadow_->set_quality(live_->shadow_quality.load(std::memory_order_relaxed));
    const GLsizei size = shadow_->map_size();
    shadow_map_program_ = compile(kShadowMapVertex, kShadowMapFragment);
    shadow_factor_program_ = compile(kShadowQuadVertex, kShadowFactorFragment);
    shadow_apply_program_ = compile(kShadowQuadVertex, kShadowApplyFragment);
    shadow_facing_program_ = compile(kShadowFacingVertex, kShadowFacingFragment);
    shadow_ready_ = shadow_facing_program_ != 0 && shadow_map_program_ != 0 && shadow_factor_program_ != 0 && shadow_apply_program_ != 0;
    if (shadow_ready_) {
        gl_.ActiveTexture(GL_TEXTURE0);
        for (int i = 0; i < shadow::kMaps; ++i) {
            gl_.GenTextures(1, &shadow_color_[i]);
            gl_.BindTexture(GL_TEXTURE_2D, shadow_color_[i]);
            gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_R8, size, size, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
            set_texture_params(false, true, true);
            gl_.GenTextures(1, &shadow_depth_[i]);
            gl_.BindTexture(GL_TEXTURE_2D, shadow_depth_[i]);
            gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0, GL_DEPTH_COMPONENT,
                           GL_UNSIGNED_INT, nullptr);
            set_texture_params(false, true, true);
            gl_.GenFramebuffers(1, &shadow_fbo_[i]);
            gl_.BindFramebuffer(GL_FRAMEBUFFER, shadow_fbo_[i]);
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, shadow_color_[i], 0);
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, shadow_depth_[i], 0);
            if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) shadow_ready_ = false;
        }
        gl_.GenTextures(1, &shadow_player_color_);
        gl_.BindTexture(GL_TEXTURE_2D, shadow_player_color_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_R8, shadow::Planner::kPlayerMapSize, shadow::Planner::kPlayerMapSize, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
        set_texture_params(false, true, true);
        gl_.GenTextures(1, &shadow_player_depth_);
        gl_.BindTexture(GL_TEXTURE_2D, shadow_player_depth_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, shadow::Planner::kPlayerMapSize, shadow::Planner::kPlayerMapSize, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
        set_texture_params(false, true, true);
        gl_.GenFramebuffers(1, &shadow_player_fbo_);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, shadow_player_fbo_);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, shadow_player_color_, 0);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, shadow_player_depth_, 0);
        if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) shadow_ready_ = false;
        gl_.BindTexture(GL_TEXTURE_2D, 0);
        gl_.GenVertexArrays(1, &shadow_vao_);
        gl_.GenBuffers(1, &shadow_vbo_);
        gl_.BindVertexArray(shadow_vao_);
        gl_.BindBuffer(GL_ARRAY_BUFFER, shadow_vbo_);
        gl_.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), nullptr);
        gl_.EnableVertexAttribArray(0);
        gl_.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(float), reinterpret_cast<void *>(3 * sizeof(float)));
        gl_.EnableVertexAttribArray(1);
        for (int i = 0; i < 2; ++i) {
            gl_.GenVertexArrays(1, &shadow_facing_vao_[i]);
            gl_.GenBuffers(1, &shadow_facing_vbo_[i]);
            gl_.BindVertexArray(shadow_facing_vao_[i]);
            gl_.BindBuffer(GL_ARRAY_BUFFER, shadow_facing_vbo_[i]);
            gl_.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(float), nullptr);
            gl_.EnableVertexAttribArray(0);
            gl_.VertexAttribPointer(1, 1, GL_FLOAT, GL_FALSE, 5 * sizeof(float), reinterpret_cast<void *>(3 * sizeof(float)));
            gl_.EnableVertexAttribArray(1);
            gl_.VertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, 5 * sizeof(float), reinterpret_cast<void *>(4 * sizeof(float)));
            gl_.EnableVertexAttribArray(2);
        }
        gl_.BindVertexArray(empty_vao_);
    }
    std::fprintf(stderr, "[shadow] %s: map %d, reach %g\n", shadow_ready_ ? "on" : "failed", static_cast<int>(size), static_cast<double>(shadow_->reach()));
    return shadow_ready_;
}

void GlBackend::run_shadow(RenderTarget &rt) {
    submit();
    // The size of the maps, when the menu changes it. The kept scenery's map changes too, and is drawn again.
    if (shadow_ready_ && shadow_->quality_changed()) {
        const GLsizei size = shadow_->map_size();
        gl_.ActiveTexture(GL_TEXTURE0);
        const auto resize = [&](GLuint color, GLuint depth) {
            gl_.BindTexture(GL_TEXTURE_2D, color);
            gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_R8, size, size, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
            gl_.BindTexture(GL_TEXTURE_2D, depth);
            gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
        };
        for (int i = 0; i < shadow::kMaps; ++i) resize(shadow_color_[i], shadow_depth_[i]);
        if (shadow_seen_fbo_ != 0) resize(shadow_seen_color_, shadow_seen_depth_);
        gl_.BindTexture(GL_TEXTURE_2D, 0);
    }
    if (!shadow_->gathered(frame_) || !shadow_setup()) {
        shadow_->invalidate();
        return;
    }
    shadow::Plan plan;
    if (!shadow_->plan(rt.address, frame_, plan)) return;
    const shadow::Pass &p = shadow_->pass();
    if (plan.facing_new) {
        gl_.BindBuffer(GL_ARRAY_BUFFER, shadow_facing_vbo_[p.facing]);
        gl_.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(plan.facing.size_bytes()), plan.facing.data(), GL_STREAM_DRAW);
    }
    const GLsizei size = shadow_->map_size();
    if ((plan.scenery_redraw || plan.scenery_kept) && shadow_seen_fbo_ == 0) {
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.GenTextures(1, &shadow_seen_color_);
        gl_.BindTexture(GL_TEXTURE_2D, shadow_seen_color_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_R8, size, size, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
        set_texture_params(false, true, true);
        gl_.GenTextures(1, &shadow_seen_depth_);
        gl_.BindTexture(GL_TEXTURE_2D, shadow_seen_depth_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
        set_texture_params(false, true, true);
        gl_.GenFramebuffers(1, &shadow_seen_fbo_);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, shadow_seen_fbo_);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, shadow_seen_color_, 0);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, shadow_seen_depth_, 0);
    }
    if (plan.scenery_redraw) draw_shadow_map(plan.scenery_pass, plan.scenery, false, shadow_seen_fbo_);
    if (plan.scenery_kept) {
        gl_.Disable(GL_SCISSOR_TEST);
        gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl_.DepthMask(GL_TRUE);
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, shadow_seen_fbo_);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, shadow_fbo_[p.map]);
        gl_.BlitFramebuffer(0, 0, size, size, 0, 0, size, size, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    }
    const shadow::Kept &kept = shadow_->kept(p.generation);
    shadow::MapGeometry geometry{kept.vertices, kept.ranges};
    draw_shadow_map(p, geometry, false, 0, plan.scenery_kept);
    if (p.player_half > 0.0f) {
        draw_shadow_map(p, geometry, true);
    }
    static constexpr float same_eye[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
    apply_shadow(rt, p, same_eye);
    gl_.BindVertexArray(empty_vao_);
}

// Draws the map again for `p`, from the eye space of its picture. The caller's GL state does not survive.
void GlBackend::draw_shadow_map(const shadow::Pass &p, shadow::MapGeometry &geometry, bool player, GLuint fbo, bool moving_only) {
    const float half = player ? p.player_half : p.half;
    const float *center = player ? p.player_center : p.center;
    const GLsizei size = player ? shadow::Planner::kPlayerMapSize : shadow_->map_size();
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_CULL_FACE);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.DepthMask(GL_TRUE);
    gl_.Enable(GL_DEPTH_TEST);
    gl_.DepthFunc(GL_LESS);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, fbo != 0 ? fbo : player ? shadow_player_fbo_ : shadow_fbo_[p.map]);
    gl_.Viewport(0, 0, size, size);
    gl_.ClearColor(0, 0, 0, 0);
    if (!moving_only) gl_.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    const GLuint program = shadow_map_program_;
    gl_.UseProgram(program);
    gl_.Uniform3f(uniform(program, "u_center"), center[0], center[1], center[2]);
    gl_.Uniform3f(uniform(program, "u_right"), p.right[0], p.right[1], p.right[2]);
    gl_.Uniform3f(uniform(program, "u_up"), p.up[0], p.up[1], p.up[2]);
    gl_.Uniform3f(uniform(program, "u_dir"), p.dir[0], p.dir[1], p.dir[2]);
    gl_.Uniform3f(uniform(program, "u_half"), half, half, half * 3.0f);
    gl_.Uniform1i(uniform(program, "u_tex"), 0);
    // 30 world units with the biggest map: the depth spans 6 half sides, and a coarser map needs more.
    const float coarse = player ? 1.0f : 8192.0f / static_cast<float>(size);
    gl_.Uniform1f(uniform(program, "u_push_limit"), 30.0f * coarse / (6.0f * half));
    const GLint l_xform = uniform(program, "u_uv_xform"), l_func = uniform(program, "u_alpha_func"), l_ref = uniform(program, "u_alpha_ref"),
                l_mask = uniform(program, "u_alpha_mask"), l_s = uniform(program, "u_clamp_s"), l_t = uniform(program, "u_clamp_t"),
                l_scenery = uniform(program, "u_scenery");
    gl_.BindVertexArray(shadow_vao_);
    shadow::draw_calls(geometry.ranges, player, moving_only, shadow_calls_);
    // Upload at the first pass that draws this geometry. Empty maps are still cleared above.
    if (!geometry.uploaded && !shadow_calls_.empty()) {
        gl_.BindBuffer(GL_ARRAY_BUFFER, shadow_vbo_);
        gl_.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(geometry.vertices.size_bytes()), geometry.vertices.data(),
                       GL_STREAM_DRAW);
        geometry.uploaded = true;
    }
    gl_.ActiveTexture(GL_TEXTURE0);
    for (const KeptRange &r : shadow_calls_) {
        gl_.Uniform1f(l_scenery, r.scenery ? 1.0f : 0.0f);
        gl_.Uniform1i(l_func, r.texture != 0 ? r.func : 1);
        if (r.texture != 0) {
            gl_.BindTexture(GL_TEXTURE_2D, static_cast<GLuint>(r.texture));
            gl_.Uniform4f(l_xform, r.xform[0], r.xform[1], r.xform[2], r.xform[3]);
            gl_.Uniform1i(l_ref, r.ref);
            gl_.Uniform1i(l_mask, r.mask);
            gl_.Uniform1i(l_s, r.clamp_s);
            gl_.Uniform1i(l_t, r.clamp_t);
        }
        gl_.DrawArrays(GL_TRIANGLES, static_cast<GLint>(r.first), static_cast<GLsizei>(r.count));
    }
    gl_.BindTexture(GL_TEXTURE_2D, 0);
}

// The shadows into a texture of the picture's size first (the depth cannot be read while it is attached to the target being
// drawn), then multiplied into the picture. `eye_to_map` takes this picture's eye space to the map's: x' = R * (x - t), with
// R's rows in its first nine numbers and t in the last three.
void GlBackend::apply_shadow(RenderTarget &rt, const shadow::Pass &p, const float *eye_to_map, const float *proj) {
    if (proj == nullptr) proj = p.proj;
    const GLsizei full_w = static_cast<GLsizei>(rt.width) * scale_, full_h = static_cast<GLsizei>(rt.height) * scale_;
    // At a small internal resolution there is nothing to spare. At a big one (9 times the PSP's and over) the shadows are worked out
    // at a third or a quarter of it each way: their edges come back to full size by the depth of each pixel, and in-between
    // pictures, which do this again each, no longer hold the drawing up.
    int down = scale_ >= 9 ? std::min(scale_ / 3, 4) : scale_ >= 2 ? 2 : 1;
    // How many times each pixel looks at the maps (u_taps).
    std::array<GLint, 3> taps{8, 16, 12};
    if (shadow_light()) { // as many pixels as the PSP's screen has and a half more each way, and half the looks
        down = std::max(down, std::min((2 * scale_ + 1) / 3, 4));
        taps = {5, 8, 6};
    }
    const GLsizei w = (full_w + down - 1) / down, h = (full_h + down - 1) / down;
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_DEPTH_TEST);
    gl_.DepthMask(GL_FALSE);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.ActiveTexture(GL_TEXTURE0);
    if (shadow_w_ != w || shadow_h_ != h) {
        if (shadow_factor_fbo_ != 0) {
            gl_.DeleteFramebuffers(1, &shadow_factor_fbo_);
            gl_.DeleteTextures(1, &shadow_factor_tex_);
        }
        gl_.GenTextures(1, &shadow_factor_tex_);
        gl_.BindTexture(GL_TEXTURE_2D, shadow_factor_tex_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        set_texture_params(false, true, true);
        gl_.GenFramebuffers(1, &shadow_factor_fbo_);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, shadow_factor_fbo_);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, shadow_factor_tex_, 0);
        shadow_w_ = w;
        shadow_h_ = h;
    }
    gl_.BindVertexArray(empty_vao_);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, shadow_factor_fbo_);
    gl_.Viewport(0, 0, w, h);
    const GLuint f = shadow_factor_program_;
    gl_.UseProgram(f);
    gl_.ActiveTexture(GL_TEXTURE1);
    gl_.BindTexture(GL_TEXTURE_2D, rt.depth);
    gl_.ActiveTexture(GL_TEXTURE2);
    gl_.BindTexture(GL_TEXTURE_2D, shadow_depth_[p.map]);
    gl_.Uniform1i(uniform(f, "u_depth"), 1);
    gl_.Uniform1i(uniform(f, "u_map"), 2);
    gl_.Uniform1i(uniform(f, "u_kind"), 3);
    gl_.ActiveTexture(GL_TEXTURE3);
    gl_.BindTexture(GL_TEXTURE_2D, shadow_color_[p.map]);
    gl_.Uniform1i(uniform(f, "u_player_map"), 4);
    gl_.ActiveTexture(GL_TEXTURE4);
    gl_.BindTexture(GL_TEXTURE_2D, shadow_player_depth_);
    gl_.Uniform3f(uniform(f, "u_player_center"), p.player_center[0], p.player_center[1], p.player_center[2]);
    gl_.Uniform1f(uniform(f, "u_player_half"), p.player_half);
    gl_.Uniform2f(uniform(f, "u_size"), static_cast<float>(w), static_cast<float>(h));
    gl_.Uniform4f(uniform(f, "u_proj"), proj[0], proj[1], proj[2], proj[3]);
    gl_.Uniform2f(uniform(f, "u_proj_z"), proj[4], proj[5]);
    gl_.Uniform2f(uniform(f, "u_vz"), p.vz[0], p.vz[1]);
    gl_.Uniform4f(uniform(f, "u_vp"), p.vp[0], p.vp[1], p.vp[2], p.vp[3]);
    gl_.Uniform1f(uniform(f, "u_pixel"), static_cast<float>(scale_));
    gl_.Uniform1i(uniform(f, "u_down"), down);
    gl_.Uniform3i(uniform(f, "u_taps"), taps[0], taps[1], taps[2]);
    gl_.Uniform3f(uniform(f, "u_center"), p.center[0], p.center[1], p.center[2]);
    gl_.Uniform3f(uniform(f, "u_right"), p.right[0], p.right[1], p.right[2]);
    gl_.Uniform3f(uniform(f, "u_up"), p.up[0], p.up[1], p.up[2]);
    gl_.Uniform3f(uniform(f, "u_dir"), p.dir[0], p.dir[1], p.dir[2]);
    gl_.Uniform3f(uniform(f, "u_half"), p.half, p.half, p.half * 3.0f);
    gl_.Uniform3f(uniform(f, "u_rc0"), eye_to_map[0], eye_to_map[1], eye_to_map[2]);
    gl_.Uniform3f(uniform(f, "u_rc1"), eye_to_map[3], eye_to_map[4], eye_to_map[5]);
    gl_.Uniform3f(uniform(f, "u_rc2"), eye_to_map[6], eye_to_map[7], eye_to_map[8]);
    gl_.Uniform3f(uniform(f, "u_t"), eye_to_map[9], eye_to_map[10], eye_to_map[11]);
    gl_.Uniform1f(uniform(f, "u_darkness"), p.darkness);
    gl_.Uniform3f(uniform(f, "u_fog"), p.fog[0], p.fog[1], p.fog[2]);
    gl_.Uniform1f(uniform(f, "u_bias"), shadow::Planner::kBias);
    gl_.Uniform1f(uniform(f, "u_drop"), p.drop);
    gl_.Uniform1f(uniform(f, "u_soft"), shadow::Planner::kSoft);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl_.ActiveTexture(GL_TEXTURE4);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    gl_.ActiveTexture(GL_TEXTURE3);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    gl_.ActiveTexture(GL_TEXTURE1);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    const auto facing_uniforms = [&](GLuint fp) {
        gl_.Uniform4f(uniform(fp, "u_proj"), proj[0], proj[1], proj[2], proj[3]);
        gl_.Uniform2f(uniform(fp, "u_proj_z"), proj[4], proj[5]);
        gl_.Uniform2f(uniform(fp, "u_vz"), p.vz[0], p.vz[1]);
        gl_.Uniform4f(uniform(fp, "u_vp"), p.vp[0], p.vp[1], p.vp[2], p.vp[3]);
        gl_.Uniform2f(uniform(fp, "u_target"), static_cast<float>(rt.width), static_cast<float>(rt.height));
        gl_.Uniform3f(uniform(fp, "u_rc0"), eye_to_map[0], eye_to_map[1], eye_to_map[2]);
        gl_.Uniform3f(uniform(fp, "u_rc1"), eye_to_map[3], eye_to_map[4], eye_to_map[5]);
        gl_.Uniform3f(uniform(fp, "u_rc2"), eye_to_map[6], eye_to_map[7], eye_to_map[8]);
        gl_.Uniform3f(uniform(fp, "u_t"), eye_to_map[9], eye_to_map[10], eye_to_map[11]);
        gl_.Uniform1f(uniform(fp, "u_darkness"), p.darkness);
        gl_.Uniform3f(uniform(fp, "u_fog"), p.fog[0], p.fog[1], p.fog[2]);
        const float *f = p.facing_motion;
        gl_.Uniform3f(uniform(fp, "u_f0"), f[0], f[1], f[2]);
        gl_.Uniform3f(uniform(fp, "u_f1"), f[3], f[4], f[5]);
        gl_.Uniform3f(uniform(fp, "u_f2"), f[6], f[7], f[8]);
        gl_.Uniform3f(uniform(fp, "u_ft"), f[9], f[10], f[11]);
    };
    const GLsizei facing_count = shadow_->facing_count(p.facing), clear_count = shadow_->clear_count(p.facing);
    if (facing_count != 0) {
        // Against the scene's depth, which the shader reads: the darker of the two wins.
        gl_.ActiveTexture(GL_TEXTURE1);
        gl_.BindTexture(GL_TEXTURE_2D, rt.depth);
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.Enable(GL_BLEND);
        gl_.BlendEquationSeparate(GL_MIN, GL_MIN);
        gl_.BlendFuncSeparate(GL_ONE, GL_ONE, GL_ONE, GL_ONE);
        const GLuint fp = shadow_facing_program_;
        gl_.UseProgram(fp);
        facing_uniforms(fp);
        gl_.Uniform1i(uniform(fp, "u_clear"), 0);
        gl_.Uniform1i(uniform(fp, "u_down"), down);
        gl_.Uniform1i(uniform(fp, "u_depth"), 1);
        gl_.BindVertexArray(shadow_facing_vao_[p.facing]);
        gl_.DrawArrays(GL_TRIANGLES, 0, facing_count);
        gl_.BindVertexArray(empty_vao_);
        gl_.Disable(GL_BLEND);
        gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
        gl_.ActiveTexture(GL_TEXTURE1);
        gl_.BindTexture(GL_TEXTURE_2D, 0);
        gl_.ActiveTexture(GL_TEXTURE0);
    }
    if (clear_count != 0) {
        // The listed pieces of the air write depth, so the map's shadows land on them: those are taken off here. The factor's
        // alpha stays: it says how much to blur.
        const GLuint fp = shadow_facing_program_;
        gl_.UseProgram(fp);
        facing_uniforms(fp);
        gl_.Uniform1i(uniform(fp, "u_clear"), 1);
        gl_.Uniform1i(uniform(fp, "u_down"), down);
        gl_.Uniform1i(uniform(fp, "u_depth"), 1);
        gl_.ActiveTexture(GL_TEXTURE1);
        gl_.BindTexture(GL_TEXTURE_2D, rt.depth);
        gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        gl_.BindVertexArray(shadow_facing_vao_[p.facing]);
        gl_.DrawArrays(GL_TRIANGLES, facing_count, clear_count);
        gl_.BindVertexArray(empty_vao_);
        gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl_.BindTexture(GL_TEXTURE_2D, 0);
        gl_.ActiveTexture(GL_TEXTURE0);
    }

    gl_.BindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
    // The target's depth is read here, so it must not stay attached while it is.
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    gl_.Viewport(0, 0, full_w, full_h);
    gl_.UseProgram(shadow_apply_program_);
    gl_.Uniform1i(uniform(shadow_apply_program_, "u_factor"), 2);
    gl_.Uniform1i(uniform(shadow_apply_program_, "u_depth"), 1);
    gl_.Uniform1i(uniform(shadow_apply_program_, "u_down"), down);
    gl_.Uniform1i(uniform(shadow_apply_program_, "u_step"), std::max(1, scale_ / (2 * down)));
    gl_.ActiveTexture(GL_TEXTURE1);
    gl_.BindTexture(GL_TEXTURE_2D, rt.depth);
    gl_.ActiveTexture(GL_TEXTURE2);
    gl_.BindTexture(GL_TEXTURE_2D, shadow_factor_tex_);
    // An in-between picture takes its flip's mask, drawn while the next flip is gathered.
    const bool between = &rt == &scratch_;
    const bool masked = (between ? shadow_mask_frame_ + 2u >= frame_ : shadow_mask_frame_ == frame_ && shadow_mask_depth_ == rt.depth) &&
                        shadow_mask_w_ == full_w && shadow_mask_h_ == full_h;
    gl_.Uniform1i(uniform(shadow_apply_program_, "u_mask"), 3);
    gl_.Uniform1i(uniform(shadow_apply_program_, "u_mask_on"), masked ? 1 : 0);
    gl_.Uniform4f(uniform(shadow_apply_program_, "u_proj"), proj[0], proj[1], proj[2], proj[3]);
    gl_.Uniform2f(uniform(shadow_apply_program_, "u_proj_z"), proj[4], proj[5]);
    gl_.Uniform2f(uniform(shadow_apply_program_, "u_vz"), p.vz[0], p.vz[1]);
    gl_.ActiveTexture(GL_TEXTURE3);
    gl_.BindTexture(GL_TEXTURE_2D, masked ? shadow_mask_tex_ : 0);
    gl_.Enable(GL_BLEND);
    gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    gl_.BlendFuncSeparate(GL_ZERO, GL_SRC_COLOR, GL_ZERO, GL_ONE);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, rt.depth, 0);
    gl_.Disable(GL_BLEND);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    gl_.ActiveTexture(GL_TEXTURE2);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    gl_.ActiveTexture(GL_TEXTURE1);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    gl_.ActiveTexture(GL_TEXTURE0);
}

void GlBackend::drop_smaa_targets() {
    auto drop = [&](GLuint &fbo, GLuint &tex) {
        if (fbo != 0) {
            gl_.DeleteFramebuffers(1, &fbo);
            fbo = 0;
        }
        if (tex != 0) {
            gl_.DeleteTextures(1, &tex);
            tex = 0;
        }
    };
    drop(smaa_color_fbo_, smaa_color_tex_);
    drop(smaa_edges_fbo_, smaa_edges_tex_);
    drop(smaa_blend_fbo_, smaa_blend_tex_);
    drop(smaa_out_fbo_, smaa_out_tex_);
    smaa_w_ = smaa_h_ = 0;
}

bool GlBackend::ensure_smaa(GLsizei w, GLsizei h) {
    if (smaa_failed_ || w <= 0 || h <= 0) return false;
    if (!smaa_ready_) {
        smaa_edge_prog_ = compile(smaa::vertex_shader(smaa::Pass::EdgeDetection).c_str(),
                                  smaa::fragment_shader(smaa::Pass::EdgeDetection).c_str());
        smaa_weight_prog_ = compile(smaa::vertex_shader(smaa::Pass::BlendingWeight).c_str(),
                                    smaa::fragment_shader(smaa::Pass::BlendingWeight).c_str());
        smaa_blend_prog_ = compile(smaa::vertex_shader(smaa::Pass::NeighborhoodBlending).c_str(),
                                   smaa::fragment_shader(smaa::Pass::NeighborhoodBlending).c_str());
        if (smaa_edge_prog_ == 0 || smaa_weight_prog_ == 0 || smaa_blend_prog_ == 0) {
            auto drop_prog = [&](GLuint &p) {
                if (p != 0) {
                    gl_.DeleteProgram(p);
                    p = 0;
                }
            };
            drop_prog(smaa_edge_prog_);
            drop_prog(smaa_weight_prog_);
            drop_prog(smaa_blend_prog_);
            std::fprintf(stderr, "[gl] SMAA shader compilation failed; disabling SMAA\n");
            smaa_failed_ = true;
            return false;
        }
        smaa_edge_metrics_ = uniform(smaa_edge_prog_, "u_smaa_metrics");
        smaa_edge_color_ = uniform(smaa_edge_prog_, "u_color");
        smaa_weight_metrics_ = uniform(smaa_weight_prog_, "u_smaa_metrics");
        smaa_weight_edges_ = uniform(smaa_weight_prog_, "u_edges");
        smaa_weight_area_ = uniform(smaa_weight_prog_, "u_area");
        smaa_weight_search_ = uniform(smaa_weight_prog_, "u_search");
        smaa_blend_metrics_ = uniform(smaa_blend_prog_, "u_smaa_metrics");
        smaa_blend_color_ = uniform(smaa_blend_prog_, "u_color");
        smaa_blend_weights_ = uniform(smaa_blend_prog_, "u_blend");

        gl_.UseProgram(smaa_edge_prog_);
        gl_.Uniform1i(smaa_edge_color_, 0);
        gl_.UseProgram(smaa_weight_prog_);
        gl_.Uniform1i(smaa_weight_edges_, 0);
        gl_.Uniform1i(smaa_weight_area_, 1);
        gl_.Uniform1i(smaa_weight_search_, 2);
        gl_.UseProgram(smaa_blend_prog_);
        gl_.Uniform1i(smaa_blend_color_, 0);
        gl_.Uniform1i(smaa_blend_weights_, 1);

        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 1);
        const smaa::LutView area = smaa::area_tex();
        gl_.GenTextures(1, &smaa_area_tex_);
        gl_.BindTexture(GL_TEXTURE_2D, smaa_area_tex_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RG8, area.width, area.height, 0, GL_RG, GL_UNSIGNED_BYTE, area.data);
        set_texture_params(true, true, true);

        const smaa::LutView search = smaa::search_tex();
        gl_.GenTextures(1, &smaa_search_tex_);
        gl_.BindTexture(GL_TEXTURE_2D, smaa_search_tex_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_R8, search.width, search.height, 0, GL_RED, GL_UNSIGNED_BYTE, search.data);
        set_texture_params(true, true, true);
        gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
        smaa_ready_ = true;
    }
    if (smaa_w_ != w || smaa_h_ != h || smaa_color_fbo_ == 0) {
        drop_smaa_targets();
        gl_.ActiveTexture(GL_TEXTURE0);
        const auto make_target = [&](GLuint &fbo, GLuint &tex) -> bool {
            gl_.GenTextures(1, &tex);
            gl_.BindTexture(GL_TEXTURE_2D, tex);
            gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            set_texture_params(true, true, true);
            gl_.GenFramebuffers(1, &fbo);
            gl_.BindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            return gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
        };
        if (!make_target(smaa_color_fbo_, smaa_color_tex_) ||
            !make_target(smaa_edges_fbo_, smaa_edges_tex_) ||
            !make_target(smaa_blend_fbo_, smaa_blend_tex_) ||
            !make_target(smaa_out_fbo_, smaa_out_tex_)) {
            drop_smaa_targets();
            gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
            std::fprintf(stderr, "[gl] SMAA framebuffer incomplete (%dx%d); disabling SMAA\n",
                         static_cast<int>(w), static_cast<int>(h));
            smaa_failed_ = true;
            return false;
        }
        smaa_w_ = w;
        smaa_h_ = h;
    }
    return true;
}

void GlBackend::apply_smaa(RenderTarget &rt) {
    submit();
    if (smaa_failed_) return;
    const std::uint32_t vis_w = std::min<std::uint32_t>(480u, rt.width);
    const std::uint32_t vis_h = std::min<std::uint32_t>(272u, rt.height);
    const GLsizei active_w = static_cast<GLsizei>(vis_w) * scale_;
    const GLsizei active_h = static_cast<GLsizei>(vis_h) * scale_;
    if (active_w <= 0 || active_h <= 0) return;
    if (!ensure_smaa(active_w, active_h)) {
        gl_.BindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
        gl_.BindVertexArray(vao_);
        gl_.BindBuffer(GL_ARRAY_BUFFER, vbo_);
        have_state_ = false;
        return;
    }

    const float fw = static_cast<float>(active_w);
    const float fh = static_cast<float>(active_h);
    const float inv_w = 1.0f / fw;
    const float inv_h = 1.0f / fh;

    gl_.Disable(GL_SCISSOR_TEST);
    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_CULL_FACE);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.DepthMask(GL_FALSE);

    // Isolate the visible 480x272*scale area so the unused 480..512 stride margin cannot bleed into edge detection.
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, rt.fbo);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, smaa_color_fbo_);
    gl_.BlitFramebuffer(0, 0, active_w, active_h, 0, 0, active_w, active_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    gl_.Viewport(0, 0, active_w, active_h);
    gl_.BindVertexArray(empty_vao_);
    gl_.ClearColor(0.0f, 0.0f, 0.0f, 0.0f);

    // Pass 1: Color edge detection -> smaa_edges_fbo_ (cleared every frame because the shader uses discard).
    gl_.BindFramebuffer(GL_FRAMEBUFFER, smaa_edges_fbo_);
    gl_.Clear(GL_COLOR_BUFFER_BIT);
    gl_.UseProgram(smaa_edge_prog_);
    gl_.Uniform4f(smaa_edge_metrics_, inv_w, inv_h, fw, fh);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, smaa_color_tex_);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    // Pass 2: Blending weight calculation -> smaa_blend_fbo_ (cleared every frame).
    gl_.BindFramebuffer(GL_FRAMEBUFFER, smaa_blend_fbo_);
    gl_.Clear(GL_COLOR_BUFFER_BIT);
    gl_.UseProgram(smaa_weight_prog_);
    gl_.Uniform4f(smaa_weight_metrics_, inv_w, inv_h, fw, fh);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, smaa_edges_tex_);
    gl_.ActiveTexture(GL_TEXTURE1);
    gl_.BindTexture(GL_TEXTURE_2D, smaa_area_tex_);
    gl_.ActiveTexture(GL_TEXTURE2);
    gl_.BindTexture(GL_TEXTURE_2D, smaa_search_tex_);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    // Pass 3: Neighborhood blending -> smaa_out_fbo_.
    gl_.BindFramebuffer(GL_FRAMEBUFFER, smaa_out_fbo_);
    gl_.UseProgram(smaa_blend_prog_);
    gl_.Uniform4f(smaa_blend_metrics_, inv_w, inv_h, fw, fh);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, smaa_color_tex_);
    gl_.ActiveTexture(GL_TEXTURE1);
    gl_.BindTexture(GL_TEXTURE_2D, smaa_blend_tex_);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    // Blit anti-aliased color back into the visible region of rt.fbo; rt.depth is left untouched.
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, smaa_out_fbo_);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, rt.fbo);
    gl_.BlitFramebuffer(0, 0, active_w, active_h, 0, 0, active_w, active_h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    gl_.ActiveTexture(GL_TEXTURE2);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    gl_.ActiveTexture(GL_TEXTURE1);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, 0);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
    gl_.BindVertexArray(vao_);
    gl_.BindBuffer(GL_ARRAY_BUFFER, vbo_);
    have_state_ = false;
}

void GlBackend::emit_state(const DrawSetup &setup, RenderTarget &rt) {
    const auto R = [&](std::uint32_t reg) { return key_reg(setup.key, reg); };
    const std::uint32_t sx1 = R(kScissor1) & 0x3FFu, sy1 = (R(kScissor1) >> 10u) & 0x3FFu;
    const std::uint32_t sx2 = R(kScissor2) & 0x3FFu, sy2 = (R(kScissor2) >> 10u) & 0x3FFu;
    const bool through = setup.through;
    const float *uv_xform = setup.uv_xform;

    const auto bits = [](float f) { return std::bit_cast<std::uint32_t>(f); };
    const auto word = [](auto v) { return static_cast<std::uint32_t>(v); };
    send(kSentProgram, {}, [&] {
        gl_.UseProgram(draw_program_);
        gl_.BindVertexArray(vao_);
        gl_.ActiveTexture(GL_TEXTURE0);
    });

    const bool clear = (R(kClearMode) & 1u) != 0;
    const bool textured = !clear && (R(kTextureMapEnable) & 1u) != 0;
    if (textured) {
        send(kSentTexture, {setup.texture}, [&] { gl_.BindTexture(GL_TEXTURE_2D, setup.texture); });
        // 2D art drawn smaller than its pixels would shimmer if left nearest; filtered, a texture set to repeat would
        // also blend in its opposite edge (a faint frame around the minimap), so a sized draw that stays inside its
        // texture clamps. One that repeats it (the dotted line under a menu's title) has to keep repeating.
        const bool resized = setup.hud[0] < 1.0f || setup.wide[0] < 1.0f;
        const TextureSampling sampling = resolve_texture_sampling({
            live_->texture_filter.load(std::memory_order_relaxed),
            (R(kTexFilter) & 0x100u) != 0,
            through,
            resized,
            setup.texture_hd_text,
            setup.texture_mips,
            setup.texture_filter,
        });
        const bool clamp = resized && setup.hud_clamp;
        const bool clamp_s = clamp || (R(kTexWrap) & 1u) != 0, clamp_t = clamp || (R(kTexWrap) & 0x100u) != 0;
        const std::uint32_t params = 1u | (sampling.linear ? 2u : 0u) | (clamp_s ? 4u : 0u) | (clamp_t ? 8u : 0u) |
                                     (setup.texture_mips ? 16u : 0u) | (sampling.mip_linear_blend ? 32u : 0u) |
                                     (word(live_->texture_pack_anisotropy.load(std::memory_order_relaxed)) << 8u);
        if (const auto known = sent_params_.find(setup.texture); known == sent_params_.end() || known->second != params) {
            finish_run();
            auto kept = std::move(sent_params_); // set_texture_params forgets them all
            set_texture_params(sampling.linear, clamp_s, clamp_t, setup.texture_mips, !sampling.mip_linear_blend);
            sent_params_ = std::move(kept);
            sent_params_[setup.texture] = params;
        }
    }

    send(kSentTarget, {rt.fbo, rt.width, rt.height, word(scale_)}, [&] {
        gl_.BindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
        gl_.Viewport(0, 0, static_cast<GLsizei>(rt.width) * scale_, static_cast<GLsizei>(rt.height) * scale_);
        gl_.Uniform2f(u_.target, static_cast<float>(rt.width), static_cast<float>(rt.height));
    });
    send(kSentScissorTest, {}, [&] { gl_.Enable(GL_SCISSOR_TEST); });
    const auto scissor = [&](GLint x, GLint y, GLsizei w, GLsizei h) {
        send(kSentScissor, {word(x), word(y), word(w), word(h)}, [&] { gl_.Scissor(x, y, w, h); });
    };
    const std::uint32_t x2 = std::min(sx2, rt.width - 1u), y2 = std::min(sy2, rt.height - 1u);
    if (sx1 > x2 || sy1 > y2) {
        scissor(0, 0, 0, 0);
    } else if (!setup.wide_names && (setup.hud[0] != 1.0f || setup.wide[0] != 1.0f)) { // a sized 2D draw: its scissor shrinks with it, toward the same point
        const auto at = [&](float p, float anchor) { return anchor + (p - anchor) * setup.hud[0]; };
        const auto px = [&](float p) { return static_cast<GLint>(std::lround(p * static_cast<float>(scale_))); };
        const auto across = [&](float p) { return px(setup.wide[1] + (at(p, setup.hud[1]) - setup.wide[1]) * setup.wide[0]); };
        const GLint left = across(static_cast<float>(sx1)), top = px(at(static_cast<float>(sy1), setup.hud[2]));
        const GLint right = across(static_cast<float>(x2 + 1u)), bottom = px(at(static_cast<float>(y2 + 1u), setup.hud[2]));
        scissor(left, top, std::max(0, right - left), std::max(0, bottom - top));
    } else {
        scissor(static_cast<GLint>(sx1) * scale_, static_cast<GLint>(sy1) * scale_,
                static_cast<GLsizei>(x2 - sx1 + 1u) * scale_, static_cast<GLsizei>(y2 - sy1 + 1u) * scale_);
    }

    send(kSentUvXform, {bits(uv_xform[0]), bits(uv_xform[1]), bits(uv_xform[2]), bits(uv_xform[3])},
         [&] { gl_.Uniform4f(u_.uv_xform, uv_xform[0], uv_xform[1], uv_xform[2], uv_xform[3]); });
    send(kSentClear, {clear}, [&] { gl_.Uniform1i(u_.clear, clear ? 1 : 0); });
    send(kSentTexEnable, {textured}, [&] { gl_.Uniform1i(u_.tex_enable, textured ? 1 : 0); });
    const auto toggle = [&](Sent what, GLenum capability, bool on) {
        send(what, {on}, [&] { on ? gl_.Enable(capability) : gl_.Disable(capability); });
    };
    const auto color_mask = [&](bool red, bool green, bool blue, bool alpha) {
        send(kSentColorMask, {red, green, blue, alpha}, [&] { gl_.ColorMask(red, green, blue, alpha); });
    };
    const auto depth_func = [&](GLenum func) { send(kSentDepthFunc, {func}, [&] { gl_.DepthFunc(func); }); };
    const auto depth_mask = [&](bool on) { send(kSentDepthMask, {on}, [&] { gl_.DepthMask(on ? GL_TRUE : GL_FALSE); }); };
    const auto alpha_func = [&](std::uint32_t func) { send(kSentAlphaFunc, {func}, [&] { gl_.Uniform1i(u_.alpha_func, static_cast<GLint>(func)); }); };
    const auto zrange_enable = [&](bool on) { send(kSentZRangeEnable, {on}, [&] { gl_.Uniform1i(u_.zrange_enable, on ? 1 : 0); }); };

    if (clear) {
        const std::uint32_t cm = R(kClearMode);
        const bool rgb = (cm & 0x100u) != 0, alpha = (cm & 0x200u) != 0, depth = (cm & 0x400u) != 0;
        toggle(kSentBlend, GL_BLEND, false);
        color_mask(rgb, rgb, rgb, alpha);
        toggle(kSentDepthTest, GL_DEPTH_TEST, true);
        depth_func(GL_ALWAYS);
        depth_mask(depth);
        alpha_func(1);
        zrange_enable(false);
        return;
    }

    const std::uint32_t func = R(kTexFunc);
    send(kSentTexFunc, {func & 0x10107u}, [&] {
        gl_.Uniform1i(u_.tex_func, static_cast<GLint>(func & 7u));
        gl_.Uniform1i(u_.tex_rgba, (func & 0x100u) != 0 ? 1 : 0);
        gl_.Uniform1i(u_.tex_double, (func & 0x10000u) != 0 ? 1 : 0);
    });
    send(kSentEnv, {R(kTexEnvColor)}, [&] {
        float env[3];
        unpack_rgb(R(kTexEnvColor), env);
        gl_.Uniform3f(u_.env, env[0], env[1], env[2]);
    });
    const bool fog = !through && (R(kFogEnable) & 1u) != 0;
    send(kSentFogEnable, {fog}, [&] { gl_.Uniform1i(u_.fog_enable, fog ? 1 : 0); });
    send(kSentFogColor, {R(kFogColor)}, [&] {
        float fog_color[3];
        unpack_rgb(R(kFogColor), fog_color);
        gl_.Uniform3f(u_.fog_color, fog_color[0], fog_color[1], fog_color[2]);
    });

    if ((R(kAlphaTestEnable) & 1u) != 0) {
        const std::uint32_t at = R(kAlphaTest);
        alpha_func(at & 7u);
        send(kSentAlphaRef, {at >> 8u}, [&] {
            gl_.Uniform1i(u_.alpha_ref, static_cast<GLint>((at >> 8u) & 0xFFu));
            gl_.Uniform1i(u_.alpha_mask, static_cast<GLint>((at >> 16u) & 0xFFu));
        });
    } else {
        alpha_func(1);
    }
    const std::uint32_t minz = R(kMinZ) & 0xFFFFu, maxz = R(kMaxZ) & 0xFFFFu;
    const bool zrange = !through && maxz != 0 && (minz != 0 || maxz != 0xFFFFu);
    zrange_enable(zrange);
    send(kSentZRange, {minz, maxz}, [&] { gl_.Uniform2f(u_.zrange, static_cast<float>(minz), static_cast<float>(maxz)); });

    // Depth.
    if ((R(kZTestEnable) & 1u) != 0) {
        static constexpr GLenum funcs[8] = {GL_NEVER, GL_ALWAYS, GL_EQUAL, GL_NOTEQUAL, GL_LESS, GL_LEQUAL, GL_GREATER, GL_GEQUAL};
        toggle(kSentDepthTest, GL_DEPTH_TEST, true);
        depth_func(funcs[R(kZTest) & 7u]);
        depth_mask((R(kZWriteDisable) & 1u) == 0);
    } else {
        toggle(kSentDepthTest, GL_DEPTH_TEST, false);
        depth_mask(false);
    }

    // Blending.
    if ((R(kAlphaBlendEnable) & 1u) != 0) {
        const std::uint32_t mode = R(kBlendMode);
        bool constant_a = false, constant_b = false;
        const std::uint32_t fix_a = R(kBlendFixedA), fix_b = R(kBlendFixedB);
        const GLenum src = blend_factor(mode & 0xFu, true, fix_a, constant_a);
        GLenum dst = blend_factor((mode >> 4u) & 0xFu, false, fix_b, constant_b);
        std::uint32_t constant = constant_a ? fix_a : fix_b;
        if (constant_a && constant_b && (fix_a & 0xFFFFFFu) != (fix_b & 0xFFFFFFu)) {
            // One constant color only: B = 1 - A is the usual case.
            dst = GL_ONE_MINUS_CONSTANT_COLOR;
            constant = fix_a;
        }
        if (constant_a || constant_b) {
            send(kSentBlendColor, {constant}, [&] {
                float c[3];
                unpack_rgb(constant, c);
                gl_.BlendColor(c[0], c[1], c[2], 1.0f);
            });
        }
        static constexpr GLenum equations[6] = {GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX, GL_MAX};
        const std::uint32_t eq = std::min<std::uint32_t>((mode >> 8u) & 0xFu, 5u);
        toggle(kSentBlend, GL_BLEND, true);
        send(kSentBlendMode, {equations[eq], src, dst}, [&] {
            gl_.BlendEquationSeparate(equations[eq], GL_FUNC_ADD);
            gl_.BlendFuncSeparate(src, dst, GL_ONE, GL_ZERO);
        });
    } else {
        toggle(kSentBlend, GL_BLEND, false);
    }

    // Write masks (a channel is written unless every bit of it is masked).
    const std::uint32_t mask = R(kMaskRgb);
    const bool keep_alpha = (R(kStencilTestEnable) & 1u) != 0 || (R(kMaskAlpha) & 0xFFu) == 0xFFu;
    color_mask((mask & 0xFFu) != 0xFFu, ((mask >> 8u) & 0xFFu) != 0xFFu, ((mask >> 16u) & 0xFFu) != 0xFFu, !keep_alpha);
}

void GlBackend::flush() {
    draw_batch();
    // Testing aid: MHF_GL_READBACK=1 copies drawn targets back into guest VRAM after every list, so that tests that
    // read pixels (homebrew/getest) can check the hardware renderer too.
    static const bool readback = [] {
        const char *v = std::getenv("MHF_GL_READBACK");
        return v != nullptr && v[0] == '1';
    }();
    if (readback) read_back();
}

void GlBackend::read_back() {
    submit();
    std::vector<std::uint8_t> rgba;
    for (auto &[address, rt] : targets_) {
        if (rt.last_draw != frame_) continue;
        const GLsizei w = static_cast<GLsizei>(rt.width) * scale_, h = static_cast<GLsizei>(rt.height) * scale_;
        rgba.resize(static_cast<std::size_t>(w) * h * 4u);
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, rt.fbo);
        gl_.PixelStorei(GL_PACK_ALIGNMENT, 1);
        gl_.ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
        const std::uint32_t bpp = rt.bytes_per_pixel();
        for (std::uint32_t y = 0; y < rt.height; ++y) {
            std::uint8_t *row = memory_.raw_pointer(0x04000000u + rt.address + y * rt.stride * bpp, rt.width * bpp);
            if (row == nullptr) continue;
            for (std::uint32_t x = 0; x < rt.width; ++x) {
                const std::uint8_t *p = rgba.data() + (static_cast<std::size_t>(y) * scale_ * w + static_cast<std::size_t>(x) * scale_) * 4u;
                pack_pixel(p, rt.format, row + x * bpp);
            }
        }
    }
    have_state_ = false;
}

void GlBackend::draw_batch() {
    if (batch_.empty() && raw_batch_.empty()) return;
    if (!shows_display(hud_.display()) && !setup_.through && setup_.tex_hash != 0 &&
        std::ranges::find(live_->display_signs, setup_.tex_hash) != live_->display_signs.end()) {
        batch_.clear(); // a sign of the display the player left out: neither drawn nor kept for the in-between pictures
        setup_.largest_draw = 0;
        batch_origins_.clear();
        raw_batch_.clear();
        raw_runs_.clear();
        raw_complete_ = true;
        return;
    }
    setup_.layer = batch_layer_;
    setup_.moving = shadow_->moving(batch_layer_, setup_.tex_hash, setup_.through, frame_);
    if (sharpness_pass_) {
        // The pieces over the sharpness gauge's blade (sharpness_overlay): placed with the blade already.
    } else if (setup_.through && !batch_.empty()) {
        const HudLayout::Box box = HudLayout::box_of(std::span<const GpuVertex>(batch_)); // where the game put it, before size_hud
        const bool hidden = size_hud();
        // (Portable 3rd draws it before the clock, in the layer known from the last flip.)
        const bool blade = (hud_.in_quest_hud(batch_layer_) && is_sharpness_blade(box)) ||
                           (hud_.in_third_quest_hud(batch_layer_) && is_third_sharpness_blade(box));
        if (blade && !hidden && batch_.size() == 6 && setup_.texture != 0 && live_->sharpness_left.load(std::memory_order_relaxed) >= 0.0f) {
            sharpness_overlay(box);
        }
    } else if (!batch_.empty() && shown_target(setup_.target)) {
        const bool see_through = setup_.texture != 0 && (key_reg(setup_.key, kAlphaBlendEnable) & 1u) != 0;
        setup_.overlay_stretch = hud_.note_3d(std::span<const GpuVertex>(batch_), (key_reg(setup_.key, kClearMode) & 1u) != 0,
                                              see_through && (key_reg(setup_.key, kZWriteDisable) & 1u) != 0,
                                              ((key_reg(setup_.key, kVertexType) >> 9u) & 3u) != 0, see_through);
    }
    if (interpolate_) {
        if (tape_.size() >= 20000) { // a game that never flips: do not keep everything
            tape_.clear();
            touched_.insert(~0u);
        }
        // A batch culled whole in this flip is kept for its triangles before clipping: in between it may show.
        // (Copied, not moved: the next batch fills the same memory instead of growing its own from nothing.)
        tape_.push_back({setup_, batch_, batch_origins_, raw_batch_, raw_runs_, raw_complete_});
    }
    if (!setup_.through) HudLayout::widen(std::span<GpuVertex>(batch_), setup_.overlay_stretch); // recorded as placed; widened only to be drawn
    if (!batch_.empty()) {
        const shadow::Batch shadow_batch = this->shadow_batch(setup_);
        const std::span<const GpuVertex> vertices(batch_);
        const bool haze = shadow_->is_haze(shadow_batch, vertices);
        if (shadow_->run_before(shadow_batch, vertices, haze, frame_)) {
            if (const auto it = targets_.find(setup_.target); it != targets_.end()) run_shadow(it->second);
        }
        const bool effect = shadow_effect(setup_, batch_.data(), batch_.size());
        const std::size_t first = pending_vertices_.size();
        pending_.push_back({setup_, static_cast<std::uint32_t>(pending_vertices_.size()), static_cast<std::uint32_t>(batch_.size()), effect});
        pending_vertices_.insert(pending_vertices_.end(), batch_.begin(), batch_.end());
        // A see-through effect that keeps no depth (a splash, dust), drawn before the shadows of its scene: what it covers is
        // written down, for the shade of the ground behind it not to show through.
        if (const shadow::MaskUse use = shadow_->after(shadow_batch, vertices, haze, effect, frame_); use.wanted && !shadow_light()) {
            // The mask draws the effect's vertices again, over the scene so far: it is sent now, and they stay in the buffer. (Only
            // then: a buffer for each batch of a scene is hundreds of them, which held a phone's drawing up.)
            submit();
            if (const auto it = targets_.find(setup_.target); it != targets_.end()) {
                shadow_mask_effect(it->second, static_cast<GLint>(first), static_cast<GLsizei>(batch_.size()), use);
            }
        }
        if (pending_vertices_.size() >= kPendingVertices) submit();
    }
    batch_.clear();
    setup_.largest_draw = 0;
    batch_origins_.clear();
    raw_batch_.clear();
    raw_runs_.clear();
    raw_complete_ = true;
    if (!sharpness_pass_ && !sharpness_vertices_.empty()) {
        // Right after the blade, before its outline: the same texture with the state of its own (sharpness_overlay),
        // through everything a batch goes through (in-between pictures included). The game's state comes back after.
        const DrawSetup kept = setup_;
        setup_ = sharpness_setup_;
        batch_.swap(sharpness_vertices_);
        sharpness_vertices_.clear();
        sharpness_pass_ = true;
        draw_batch();
        sharpness_pass_ = false;
        setup_ = kept;
    }
}

// The sharpness gauge: the blade's sprite was just placed (size_hud) in batch_. Its texels are read once per texture
// to find the blade's columns (a texture pack's blade may be smaller than the sprite); then the worn part, darkened, and
// a light edge where what is left ends are cut from the same sprite, to be drawn with the texture modulated by their
// colour (the game tints the white blade the same way, but the state is set here so it does not depend on it).
void GlBackend::sharpness_overlay(const HudLayout::Box &box) {
    const auto size = texture_sizes_.find(setup_.texture);
    if (size == texture_sizes_.end()) return; // an HD text page or a copy of a target: not the blade
    float u_lo = 1e9f, u_hi = -1e9f, v_lo = 1e9f, v_hi = -1e9f;
    for (const GpuVertex &v : batch_) {
        u_lo = std::min(u_lo, v.u);
        u_hi = std::max(u_hi, v.u);
        v_lo = std::min(v_lo, v.v);
        v_hi = std::max(v_hi, v.v);
    }
    // Through mode: 0..1 across the game's texture; a pack's image covers it scaled (uv_xform), as the shader samples it.
    const auto [tw, th] = size->second;
    const auto texel = [](float t, float scale, float offset, int n) {
        return std::clamp(static_cast<int>(std::lround((t * scale + offset) * static_cast<float>(n))), 0, n);
    };
    const int x0 = texel(u_lo, setup_.uv_xform[0], setup_.uv_xform[2], tw), x1 = texel(u_hi, setup_.uv_xform[0], setup_.uv_xform[2], tw);
    const int y0 = texel(v_lo, setup_.uv_xform[1], setup_.uv_xform[3], th), y1 = texel(v_hi, setup_.uv_xform[1], setup_.uv_xform[3], th);
    if (x1 <= x0 || y1 <= y0) return;
    const std::array<int, 4> rect{x0, y0, x1 - x0, y1 - y0};
    if (!blade_texels_ || blade_texels_->texture != setup_.texture || blade_texels_->rect != rect) {
        // Read through a framebuffer (OpenGL ES has no glGetTexImage): only the sprite's texels, once.
        submit();
        GLint read_before = 0, draw_before = 0;
        gl_.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_before);
        gl_.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_before);
        GLuint fbo = 0, copy = 0;
        gl_.GenFramebuffers(1, &fbo);
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        gl_.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, setup_.texture, 0);
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(rect[2]) * static_cast<std::size_t>(rect[3]) * 4u);
        BladeTexels measured{setup_.texture, rect, std::nullopt};
        bool read = false;
        if (gl_.CheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
            gl_.PixelStorei(GL_PACK_ALIGNMENT, 1);
            gl_.ReadPixels(rect[0], rect[1], rect[2], rect[3], GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
            read = true;
        } else {
            // A compressed image (a pack's, in ASTC on Android) cannot be a framebuffer: it is drawn into one that can,
            // the sprite's texels only (the viewport puts the whole texture around them), and read from there. Its rows
            // come upside down, which the columns do not mind.
            gl_.GenTextures(1, &copy);
            sent_params_.clear(); // the name may have been another texture's
            gl_.ActiveTexture(GL_TEXTURE0);
            gl_.BindTexture(GL_TEXTURE_2D, copy);
            gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, rect[2], rect[3], 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            gl_.BindFramebuffer(GL_FRAMEBUFFER, fbo);
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, copy, 0);
            if (gl_.CheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                gl_.Disable(GL_DEPTH_TEST);
                gl_.Disable(GL_SCISSOR_TEST);
                gl_.Disable(GL_BLEND);
                gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
                gl_.Viewport(-rect[0], -(th - rect[1] - rect[3]), tw, th);
                gl_.UseProgram(overlay_program_);
                gl_.Uniform1i(overlay_tex_, 0);
                gl_.Uniform1f(overlay_alpha_, 1.0f);
                gl_.Uniform2f(overlay_uv_max_, 1.0f, 1.0f);
                gl_.BindTexture(GL_TEXTURE_2D, setup_.texture);
                gl_.BindVertexArray(empty_vao_);
                gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
                gl_.PixelStorei(GL_PACK_ALIGNMENT, 1);
                gl_.ReadPixels(0, 0, rect[2], rect[3], GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                read = true;
            }
            gl_.BindTexture(GL_TEXTURE_2D, 0);
            gl_.BindVertexArray(vao_);
            gl_.BindBuffer(GL_ARRAY_BUFFER, vbo_);
            have_state_ = false;
        }
        if (read) {
            if (const auto columns = blade_columns(rgba, rect[2], rect[3])) {
                // As fractions of the texture's width, then back in the sprite's coordinates (before uv_xform).
                const float scale = setup_.uv_xform[0], offset = setup_.uv_xform[2];
                const auto to_u = [&](float c) {
                    return ((static_cast<float>(rect[0]) + c * static_cast<float>(rect[2])) / static_cast<float>(tw) - offset) / scale;
                };
                measured.columns = std::array<float, 2>{to_u((*columns)[0]), to_u((*columns)[1])};
            }
        }
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(read_before));
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, static_cast<GLuint>(draw_before));
        gl_.DeleteFramebuffers(1, &fbo);
        if (copy != 0) gl_.DeleteTextures(1, &copy);
        std::fprintf(stderr, "[sharpness] blade in a %dx%d texture, texels %d,%d %dx%d: %s\n", tw, th, rect[0], rect[1], rect[2],
                     rect[3], measured.columns ? "found" : "not found");
        blade_texels_ = measured;
    }
    if (!blade_texels_->columns) return;
    // The hilt is on the side of the sprite's left edge (where the game puts the handle), the tip on the other.
    float u_at_left = batch_[0].u, x_left = batch_[0].x;
    for (const GpuVertex &v : batch_) {
        if (v.x < x_left) x_left = v.x, u_at_left = v.u;
    }
    auto blade = *blade_texels_->columns;
    if (std::fabs(blade[1] - u_at_left) < std::fabs(blade[0] - u_at_left)) std::swap(blade[0], blade[1]);
    if (is_third_sharpness_blade(box)) {
        const float *at = kThirdSharpnessBladeBox;
        blade = blade_past_handle(blade, u_at_left, u_at_left == u_lo ? u_hi : u_lo, (kThirdSharpnessBladeShown - at[0]) / (at[2] - at[0]));
    }
    // The light edge: 0.8 of the canvas's pixels wide, as the sprite measures them before sizing.
    const float edge = 0.8f * (u_hi - u_lo) / std::max(1.0f, box.x2 - box.x1);
    const BladeParts parts = blade_parts(blade, live_->sharpness_left.load(std::memory_order_relaxed), edge);
    const auto add = [&](const std::optional<std::array<float, 2>> &columns, std::uint8_t grey, std::uint8_t alpha) {
        if (!columns) return;
        std::array<GpuVertex, 6> piece;
        std::copy_n(batch_.begin(), 6, piece.begin());
        if (!cut_sprite_to_columns(std::span<GpuVertex>(piece), (*columns)[0], (*columns)[1])) return;
        for (GpuVertex &v : piece) {
            v.color[0] = v.color[1] = v.color[2] = grey;
            v.color[3] = static_cast<std::uint8_t>(alpha * v.color[3] / 255u);
        }
        sharpness_vertices_.insert(sharpness_vertices_.end(), piece.begin(), piece.end());
    };
    add(parts.worn, 0, 158);   // black at 62 %
    add(parts.edge, 255, 217); // white at 85 %
    if (sharpness_vertices_.empty()) return;
    // The texture modulated by the vertices' colour, blended over what is there.
    sharpness_setup_ = setup_;
    const auto set = [&](std::uint32_t reg, std::uint32_t value) {
        const int i = kKeyIndex[reg & 0xFFu];
        if (i >= 0) sharpness_setup_.key[static_cast<std::size_t>(i)] = value;
    };
    set(kTexFunc, (key_reg(setup_.key, kTexFunc) & ~0x10007u) | 0x100u); // modulate, with the texture's alpha, not doubled
    set(kAlphaBlendEnable, 1u);
    set(kBlendMode, 0x2u | (0x3u << 4u)); // source alpha, one minus source alpha, added
}

// Draws vertices [first, first + count) of the bound buffer again into the mask (its alpha, gathered as
// 1 - (1 - a)(1 - b); and the nearest depth), against the scene's depth, which it does not change. The draw state stays
// as emit_state set it.
void GlBackend::shadow_mask_effect(RenderTarget &rt, GLint first, GLsizei count, const shadow::MaskUse &use) {
    const GLsizei w = static_cast<GLsizei>(rt.width) * scale_, h = static_cast<GLsizei>(rt.height) * scale_;
    if (shadow_mask_fbo_ == 0) {
        gl_.GenFramebuffers(1, &shadow_mask_fbo_);
        gl_.GenTextures(1, &shadow_mask_tex_);
    }
    if (shadow_mask_w_ != w || shadow_mask_h_ != h) {
        gl_.BindTexture(GL_TEXTURE_2D, shadow_mask_tex_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA32F, w, h, 0, GL_RGBA, GL_FLOAT, nullptr); // r: covered, a: nearest depth
        set_texture_params(false, true, true);
        gl_.BindTexture(GL_TEXTURE_2D, 0);
        shadow_mask_w_ = w;
        shadow_mask_h_ = h;
        shadow_mask_depth_ = 0;
    }
    gl_.BindFramebuffer(GL_FRAMEBUFFER, shadow_mask_fbo_);
    if (shadow_mask_depth_ != rt.depth) {
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, shadow_mask_tex_, 0);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, rt.depth, 0);
        shadow_mask_depth_ = rt.depth;
        shadow_mask_frame_ = 0;
    }
    if (shadow_mask_frame_ != frame_) { // the first effect of this frame: nothing covered yet
        gl_.Disable(GL_SCISSOR_TEST);
        gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl_.ClearColor(0, 0, 0, 1); // nothing covered, as far as can be
        gl_.Clear(GL_COLOR_BUFFER_BIT);
        gl_.ClearColor(0, 0, 0, 0);
        gl_.Enable(GL_SCISSOR_TEST); // emit_state always has it on: its rectangle is still the batch's
        shadow_mask_frame_ = frame_;
    }
    const bool lifted = use.lifted;
    gl_.ColorMask(lifted ? GL_FALSE : GL_TRUE, lifted ? GL_TRUE : GL_FALSE, GL_FALSE, GL_TRUE); // a glow into g, the rest into r
    gl_.DepthMask(GL_FALSE);
    // The in-between pictures take this mask too, where what moves stands elsewhere already: what it hides of an effect goes in as
    // well, or its outline at the flip stayed as a dark copy of it (as VulkanBackend::mask_pipeline).
    if (interpolate_) gl_.Disable(GL_DEPTH_TEST);
    gl_.Enable(GL_BLEND);
    gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_MIN); // covered gathered; the nearest depth kept
    gl_.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ONE, GL_ONE);
    // A glow covers by the light it adds; the rest by its alpha.
    gl_.Uniform1i(uniform(draw_program_, "u_mask_out"), use.glow ? 2 : 1);
    gl_.DrawArrays(GL_TRIANGLES, first, count);
    gl_.Uniform1i(uniform(draw_program_, "u_mask_out"), 0);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.DepthMask(GL_TRUE);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, rt.fbo);
    have_state_ = false; // blending, masks: the next batch sets its own again
}

// What the shadows' rules read of a batch (shadow::Batch).
shadow::Batch GlBackend::shadow_batch(const DrawSetup &setup) const {
    const auto R = [&](std::uint32_t reg) { return key_reg(setup.key, reg); };
    shadow::Batch b;
    b.through = setup.through;
    b.clear = (R(kClearMode) & 1u) != 0;
    b.textured = setup.texture != 0;
    b.skinned = ((R(kVertexType) >> 9u) & 3u) != 0;
    b.blended = (R(kAlphaBlendEnable) & 1u) != 0;
    b.depth_test = (R(kZTestEnable) & 1u) != 0;
    b.depth_write = (R(kZWriteDisable) & 1u) == 0;
    b.blend_mode = R(kBlendMode);
    b.blend_fixed_b = R(kBlendFixedB);
    b.tex_hash = setup.tex_hash;
    b.layer = setup.layer;
    b.target = setup.target;
    b.moving = setup.moving;
    b.haze = setup.haze;
    b.listed = setup.listed;
    b.largest_draw = setup.largest_draw;
    return b;
}

bool GlBackend::shadow_effect(const DrawSetup &setup, const GpuVertex *vertices, std::size_t count) {
    return shadow_->effect(shadow_batch(setup), std::span<const GpuVertex>(vertices, count));
}

// HUD size and widescreen for the 2D batch about to be drawn (hud_layout.cpp): placed, its vertices moved, and its
// scissor follows them (emit_state). Returns whether the display's setting leaves all of it out.
bool GlBackend::size_hud() {
    HudLayout::Batch2d batch;
    batch.layer = batch_layer_;
    batch.target = setup_.target;
    batch.clear = (key_reg(setup_.key, kClearMode) & 1u) != 0;
    batch.self_sampled = setup_.self_sampled;
    batch.textured = setup_.texture != 0;
    batch.tex_width = setup_.tex_width;
    batch.backdrop = setup_.backdrop;
    batch.tex_height = setup_.tex_height;
    batch.scissor1 = key_reg(setup_.key, kScissor1);
    batch.scissor2 = key_reg(setup_.key, kScissor2);
    batch.blend = key_reg(setup_.key, kAlphaBlendEnable);
    const HudLayout::Placement p = hud_.place_2d(std::span<GpuVertex>(batch_), batch, live_->hud_size.load(std::memory_order_relaxed));
    setup_.hud[0] = p.scale;
    setup_.hud[1] = p.ax;
    setup_.hud[2] = p.ay;
    setup_.wide[0] = p.narrow;
    setup_.wide[1] = p.toward;
    setup_.hud_clamp = p.clamp;
    setup_.wide_names = p.keep_scissor;
    return p.hidden;
}

void GlBackend::submit() {
    if (pending_.empty()) return;
    gl_.BindBuffer(GL_ARRAY_BUFFER, vbo_);
    gl_.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(pending_vertices_.size() * sizeof(GpuVertex)), pending_vertices_.data(),
                   GL_STREAM_DRAW);
    forget_state();
    for (const PendingDraw &d : pending_) {
        const auto target = targets_.find(d.setup.target);
        if (target == targets_.end()) continue;
        emit_state(d.setup, target->second);
        if (d.effect) send(kSentDepthMask, {0u}, [&] { gl_.DepthMask(GL_FALSE); });
        draw_range(d.first, d.count);
    }
    finish_run();
    // The other passes count on being able to write depth after an effect.
    if (sent_known_[kSentDepthMask] && sent_[kSentDepthMask][0] == 0u) gl_.DepthMask(GL_TRUE);
    pending_.clear();
    pending_vertices_.clear();
}

// ---------------------------------------------------------------- transfers and presentation

void GlBackend::upload_rect(RenderTarget &rt, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h) {
    const std::uint32_t bpp = rt.bytes_per_pixel();
    pixels_.resize(static_cast<std::size_t>(w) * h);
    for (std::uint32_t row = 0; row < h; ++row) {
        const std::uint32_t address = 0x04000000u + rt.address + ((y + row) * rt.stride + x) * bpp;
        const std::uint8_t *p = memory_.raw_pointer(address, w * bpp);
        for (std::uint32_t col = 0; col < w; ++col) {
            pixels_[static_cast<std::size_t>(row) * w + col] = p != nullptr ? framebuffer_pixel(p + col * bpp, rt.format) : 0u;
        }
    }
    gl_.BindTexture(GL_TEXTURE_2D, upload_texture_);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0, GL_RGBA,
                   GL_UNSIGNED_BYTE, pixels_.data());
    set_texture_params(false, true, true);
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, copy_fbo_);
    gl_.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, upload_texture_, 0);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, rt.fbo);
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.BlitFramebuffer(0, 0, static_cast<GLint>(w), static_cast<GLint>(h), static_cast<GLint>(x) * scale_,
                        static_cast<GLint>(y) * scale_, static_cast<GLint>(x + w) * scale_, static_cast<GLint>(y + h) * scale_,
                        GL_COLOR_BUFFER_BIT, GL_NEAREST);
}

// A rectangle of a render target written into guest RAM at the PSP's resolution, in the target's format: each PSP pixel is
// the average of the scale x scale pixels drawn for it.
void GlBackend::copy_to_ram(RenderTarget &from, std::uint32_t src, std::uint32_t sx, std::uint32_t sy, std::uint32_t dst,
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
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * h * 4u);
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, from.fbo);
    gl_.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl_.ReadPixels(static_cast<GLint>(fx * s), static_cast<GLint>(fy * s), static_cast<GLsizei>(w), static_cast<GLsizei>(h),
                   GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    const std::uint32_t samples = s * s;
    for (std::uint32_t y = 0; y < height; ++y) {
        std::uint8_t *row = memory_.raw_pointer(dst + ((dy + y) * dst_stride + dx) * bpp, width * bpp);
        if (row == nullptr) continue;
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint32_t sum[4]{};
            for (std::uint32_t j = 0; j < s; ++j) {
                const std::uint8_t *p = rgba.data() + ((static_cast<std::size_t>(y) * s + j) * w + static_cast<std::size_t>(x) * s) * 4u;
                for (std::uint32_t i = 0; i < s; ++i, p += 4) {
                    for (int c = 0; c < 4; ++c) sum[c] += p[c];
                }
            }
            const std::uint8_t pixel[4] = {static_cast<std::uint8_t>(sum[0] / samples), static_cast<std::uint8_t>(sum[1] / samples),
                                           static_cast<std::uint8_t>(sum[2] / samples), static_cast<std::uint8_t>(sum[3] / samples)};
            pack_pixel(pixel, from.format, row + x * bpp);
        }
    }
}

void GlBackend::block_transfer(std::uint32_t src, std::uint32_t /*src_stride: the target's own*/, std::uint32_t sx, std::uint32_t sy,
                               std::uint32_t dst, std::uint32_t dst_stride, std::uint32_t dx, std::uint32_t dy,
                               std::uint32_t width, std::uint32_t height, std::uint32_t bpp) {
    draw_batch();
    submit();
    have_state_ = false; // GL state is changed below
    const bool src_vram = (src & 0x0F000000u) == 0x04000000u, dst_vram = (dst & 0x0F000000u) == 0x04000000u;
    RenderTarget *from = src_vram ? find_target(src & 0x001FFFFFu, true) : nullptr;
    if (!dst_vram) {
        // Into RAM: the GE already copied the bytes, but out of a framebuffer it has drawn they are stale, since the
        // picture only lives in the render target. Read that part back (the quest-end screen keeps a copy of the last
        // hunting picture this way and showed black).
        if (from != nullptr && from->bytes_per_pixel() == bpp) copy_to_ram(*from, src, sx, sy, dst, dst_stride, dx, dy, width, height);
        return;
    }
    const std::uint32_t format = bpp == 4 ? 3u : 1u;
    if (from != nullptr && from->bytes_per_pixel() == bpp) {
        // Framebuffer to framebuffer (or to a texture area): copy on the GPU at full resolution.
        const std::uint32_t src_offset = ((src & 0x001FFFFFu) - from->address) / bpp;
        const std::uint32_t fx = src_offset % from->stride + sx, fy = src_offset / from->stride + sy;
        RenderTarget &to = target_for(dst & 0x001FFFF0u, dst_stride, format, dy + height);
        to.last_draw = frame_;
        touched_.insert(to.address);
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, from->fbo);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, to.fbo);
        gl_.Disable(GL_SCISSOR_TEST);
        gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const GLint s = scale_;
        if (from == &to) {
            // Source and destination in one target: copy the source out first (overlapping blits are undefined).
            const GLsizei w = static_cast<GLsizei>(from->width) * s, h = static_cast<GLsizei>(from->height) * s;
            gl_.BindTexture(GL_TEXTURE_2D, copy_texture_);
            if (copy_width_ != static_cast<std::uint32_t>(w) || copy_height_ != static_cast<std::uint32_t>(h)) {
                gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                copy_width_ = static_cast<std::uint32_t>(w);
                copy_height_ = static_cast<std::uint32_t>(h);
            }
            gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, copy_fbo_);
            gl_.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, copy_texture_, 0);
            gl_.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, copy_fbo_);
            gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, to.fbo);
        }
        gl_.BlitFramebuffer(static_cast<GLint>(fx) * s, static_cast<GLint>(fy) * s, static_cast<GLint>(fx + width) * s,
                            static_cast<GLint>(fy + height) * s, static_cast<GLint>(dx) * s, static_cast<GLint>(dy) * s,
                            static_cast<GLint>(dx + width) * s, static_cast<GLint>(dy + height) * s, GL_COLOR_BUFFER_BIT,
                            GL_NEAREST);
        return;
    }
    // CPU-made pixels copied into a framebuffer the GE draws to: bring them into the render target.
    if (RenderTarget *to = find_target(dst & 0x001FFFFFu, true)) {
        touched_.insert(to->address);
        const std::uint32_t offset = ((dst & 0x001FFFFFu) - to->address) / to->bytes_per_pixel();
        upload_rect(*to, offset % to->stride + dx, offset / to->stride + dy, width, height);
    }
}

void GlBackend::present(std::uint32_t address, std::uint32_t stride, std::uint32_t pixel_format) {
    draw_batch();
    submit();
    have_state_ = false;
    flush_pictures(); // pictures of the previous flip that never got their turn
    pace_mid_list();
    apply_live_scale();
    const std::uint32_t offset = address & 0x001FFFFFu;
    GLuint texture = 0;
    float uv_max[2] = {1, 1};
    RenderTarget *drawn = nullptr;
    const auto it = targets_.find(offset);
    // A target the GE drew since the last flip (or the one before) shows what the game rendered; otherwise the CPU
    // made this screen (movies, loading screens), so show guest memory.
    if (it != targets_.end() && it->second.last_draw + 1 >= frame_) {
        drawn = &it->second;
        hud_.shown(offset); // the HUD is sized on the screens the game shows (two or three, in turn)
        // 3D-only frames (no 2D HUD draw after 3D) run SMAA here before interpolation slots, present, or VRAM readback.
        if (live_->smaa.load(std::memory_order_relaxed) && smaa_scene_frame_ == frame_ &&
            smaa_done_frame_ != frame_ && smaa_scene_address_ == drawn->address) {
            smaa_done_frame_ = frame_;
            apply_smaa(*drawn);
        }
        texture = it->second.color;
        uv_max[0] = 480.0f / static_cast<float>(it->second.width);
        uv_max[1] = 272.0f / static_cast<float>(it->second.height);
    } else {
        // The CPU made this screen, so it is whatever the game wrote: the framebuffer in VRAM (`0x04xxxxxx` memory,
        // the usual case), or an address of the game's own that it flips `sceDisplaySetFrameBuf` between, which is
        // where the movie player draws its pictures (the GE never touches those).
        const std::uint32_t bpp = pixel_format == 3 ? 4u : 2u;
        const std::uint32_t minimum_stride = (address & 0x0F000000u) == 0x04000000u || (address & 0x0F000000u) == 0x08000000u
                                                 ? 480u
                                                 : 512u;
        stride = std::max(stride, minimum_stride);
        const std::size_t needed = static_cast<std::size_t>(stride) * 271u * bpp + 480u * bpp;
        if (memory_.contains(address, needed)) {
            pixels_.resize(480u * 272u);
            const std::uint8_t *base = memory_.raw_pointer(address, needed);
            for (std::uint32_t y = 0; y < 272; ++y) {
                for (std::uint32_t x = 0; x < 480; ++x) {
                    pixels_[y * 480u + x] = framebuffer_pixel(base + (y * stride + x) * bpp, pixel_format);
                }
            }
            gl_.BindTexture(GL_TEXTURE_2D, display_texture_);
            gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 480, 272, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels_.data());
            texture = display_texture_;
        }
    }

    // Widescreen: a picture with 3D in it is stretched to the window's shape; the rest keeps the PSP's.
    picture_aspect_ = hud_.picture_aspect(drawn != nullptr);
    if (interpolate_) {
        if (drawn == nullptr) ++pacing_totals_[PacingEvent::NoRenderTarget];
        if (drawn == nullptr || !present_interpolated(*drawn, uv_max)) show(texture, uv_max[0], uv_max[1]);
        if (drawn == nullptr) previous_valid_ = false;
    } else {
        ++pacing_totals_[PacingEvent::Disabled];
        show(texture, uv_max[0], uv_max[1]);
    }
    // At 2x the only midpoint is due now. When both pictures fit the adaptive
    // budget, spend one slot before readback and before the next list can
    // overwrite a sampled target. Leave one slot for the native picture.
    // tick() still checks the clock and drops a midpoint that's already late.
    if (factor_ == 2 && pacing_.active && mid_list_most_ >= 2) {
        ++mid_list_;
        tick();
    }
    copy_shown_to_vram(drawn);
    finish_flip();
    // After the flip: the next one is the first recorded for the new rate.
    if (next_factor_ > 0 && next_factor_ != factor_) {
        set_factor(next_factor_);
        static const bool log = std::getenv("MHF_INTERP_LOG") != nullptr;
        if (log) std::fprintf(stderr, "[interp] the drawing thread sets the rate: %d fps\n", factor_ * 30);
    }
    apply_live_fps();
}

// Some games read the picture on screen with the CPU: Freedom Unite turns the last hunting picture into the background
// of the quest rewards that way. The GE draws into render targets at the internal resolution and never into guest
// VRAM, so the picture shown at each flip is also copied back into its framebuffer at the PSP's 480x272. It is read
// back through a pixel buffer once the GPU has finished with it (a fence says when), so drawing never waits for it. Each
// framebuffer is copied every fourth flip at most, which keeps the cost low on a slow GPU; a game reading the screen
// finds a picture from a few flips before (a tenth of a second or so), which is what was on display.
void GlBackend::copy_shown_to_vram(RenderTarget *shown) {
    constexpr std::uint32_t kWidth = 480, kHeight = 272;
    if (pending_readback_.active) {
        // Not read back yet (a slow GPU, or a software one): try again at the next flip rather than wait here.
        if (gl_.ClientWaitSync(pending_readback_.fence, 0, 0) == GL_TIMEOUT_EXPIRED) return;
        gl_.DeleteSync(pending_readback_.fence);
        const PendingReadback p = pending_readback_;
        pending_readback_.active = false;
        gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, readback_pbo_);
        const std::size_t bytes = static_cast<std::size_t>(p.width) * p.height * 4u;
        const auto *mapped = static_cast<const std::uint8_t *>(
            gl_.MapBufferRange(GL_PIXEL_PACK_BUFFER, 0, static_cast<GLsizeiptr>(bytes), GL_MAP_READ_BIT));
        if (mapped != nullptr) {
            pixels_.resize(480u * 272u);
            auto *const rgba = reinterpret_cast<std::uint8_t *>(pixels_.data());
            copy_mapped(rgba, mapped, bytes);
            gl_.UnmapBuffer(GL_PIXEL_PACK_BUFFER);
            const std::uint32_t bpp = p.format == 3 ? 4u : 2u;
            for (std::uint32_t y = 0; y < p.height; ++y) {
                std::uint8_t *row = memory_.raw_pointer(0x04000000u + p.address + y * p.stride * bpp, p.width * bpp);
                if (row == nullptr) continue;
                const std::uint8_t *line = rgba + static_cast<std::size_t>(y) * p.width * 4u;
                if (p.format == 3) {
                    std::memcpy(row, line, p.width * 4u); // the same bytes as RGBA8
                    continue;
                }
                for (std::uint32_t x = 0; x < p.width; ++x) pack_pixel(line + x * 4u, p.format, row + x * bpp);
            }
        }
        gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    // Each framebuffer is copied at most every fourth flip. Counting flips instead would copy only one framebuffer of a
    // double-buffered game (they take turns), and the game would read the other one black.
    if (shown == nullptr || (shown->copied != 0 && frame_ + 1 - shown->copied < 4)) return;
    shown->copied = frame_ + 1;
    if (readback_fbo_ == 0) {
        gl_.GenTextures(1, &readback_texture_);
        gl_.BindTexture(GL_TEXTURE_2D, readback_texture_);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kWidth, kHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gl_.GenFramebuffers(1, &readback_fbo_);
        gl_.BindFramebuffer(GL_FRAMEBUFFER, readback_fbo_);
        gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, readback_texture_, 0);
        gl_.GenBuffers(1, &readback_pbo_);
        gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, readback_pbo_);
        gl_.BufferData(GL_PIXEL_PACK_BUFFER, static_cast<GLsizeiptr>(kWidth * kHeight * 4u), nullptr, GL_STREAM_READ);
        gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    }
    const std::uint32_t width = std::min(kWidth, shown->width), height = std::min(kHeight, shown->height);
    const GLint s = scale_;
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, shown->fbo);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, readback_fbo_);
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.BlitFramebuffer(0, 0, static_cast<GLint>(width) * s, static_cast<GLint>(height) * s, 0, 0, static_cast<GLint>(width),
                        static_cast<GLint>(height), GL_COLOR_BUFFER_BIT, GL_LINEAR);
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, readback_fbo_);
    gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, readback_pbo_);
    gl_.PixelStorei(GL_PACK_ALIGNMENT, 1);
    gl_.ReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height), GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl_.BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    pending_readback_ = {true, gl_.FenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0), shown->address, shown->stride, shown->format, width,
                         height};
    have_state_ = false;
}

// Puts a picture on the window: letterboxed to the PSP's 480:272 (or stretched wider, widescreen), with the dialog
// overlay on top, which always keeps the PSP's shape.
void GlBackend::show(GLuint texture, float uv_max_x, float uv_max_y, bool interpolated) {
    const auto show_start = std::chrono::steady_clock::now();
    last_texture_ = texture;
    last_uv_[0] = uv_max_x;
    last_uv_[1] = uv_max_y;
    last_show_ = show_start;
#if defined(__ANDROID__)
    // Android takes the window's surface away while the app is in the background and gives it a new one when it comes
    // back. SDL makes the context current again only on the thread that handles events, and this is another one:
    // follow the surface here. Until then there is nowhere to draw, and what is drawn all the same (the menu, sixty
    // times a second) piles up in the driver and has to be worked through when the app comes back.
    if (in_background_) return;
    void *const surface =
        SDL_GetPointerProperty(SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_ANDROID_SURFACE_POINTER, nullptr);
    if (surface == nullptr) return;
    if (came_back_.exchange(false) || surface != bound_surface_) {
        SDL_GL_MakeCurrent(window_, nullptr); // SDL skips making current what it thinks is current already
        SDL_GL_MakeCurrent(window_, context_);
        SDL_GL_SetSwapInterval(0); // the interval belongs to the surface
        bound_surface_ = surface;
    }
#endif
    int window_w = 0, window_h = 0;
    SDL_GetWindowSizeInPixels(window_, &window_w, &window_h);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.Viewport(0, 0, window_w, window_h);
    gl_.ClearColor(0, 0, 0, 1);
    gl_.Clear(GL_COLOR_BUFFER_BIT);
    bool menu = false;
    if (overlay_ != nullptr) {
        std::lock_guard lock(overlay_->mutex);
        menu = overlay_->continuous;
    }
    if (menu && texture != 0 && window_w > 0 && window_h > 0) {
        // The menu is open: the whole window shows the game running behind it, blurred and darkened.
        if (!blur_ready_ || blur_source_ != texture || !redraw_only_) build_blur(texture, uv_max_x, uv_max_y);
        draw_blurred_background(window_w, window_h);
        have_state_ = false;
    } else if (texture != 0 && window_w > 0 && window_h > 0) {
        blur_ready_ = false;
        // At the picture's shape: the PSP's 480:272, or wider for a 3D picture with widescreen on (picture_aspect_).
        int w = window_w, h = static_cast<int>(std::lround(static_cast<float>(window_w) / picture_aspect_));
        if (h > window_h) {
            h = window_h;
            w = static_cast<int>(std::lround(static_cast<float>(window_h) * picture_aspect_));
        }
        gl_.Viewport((window_w - w) / 2, (window_h - h) / 2, w, h);
        gl_.Disable(GL_DEPTH_TEST);
        gl_.Disable(GL_BLEND);
        gl_.UseProgram(present_program_);
        gl_.Uniform1i(present_tex_, 0);
        gl_.Uniform2f(present_uv_max_, uv_max_x, uv_max_y);
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.BindTexture(GL_TEXTURE_2D, texture);
        set_texture_params(true, true, true);
        gl_.BindVertexArray(empty_vao_);
        gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    if (window_w > 0 && window_h > 0) {
        float overlay_aspect = 480.0f / 272.0f;
        if (overlay_ != nullptr) {
            std::lock_guard lock(overlay_->mutex);
            if (overlay_->aspect > 0.0f) overlay_aspect = overlay_->aspect;
        }
        int w = window_w, h = static_cast<int>(std::lround(static_cast<float>(window_w) / overlay_aspect));
        if (h > window_h) {
            h = window_h;
            w = static_cast<int>(std::lround(static_cast<float>(window_h) * overlay_aspect));
        }
        gl_.Viewport((window_w - w) / 2, (window_h - h) / 2, w, h);
        draw_overlay();
        if (!live_->fps_counter) fps_.reset();
        else if (!menu && shows_display(live_->screen_display->load(std::memory_order_relaxed))) draw_fps(window_w, window_h);
    }
    dump_window(window_w, window_h);
    const auto swap_start = std::chrono::steady_clock::now();
    const bool swapped = SDL_GL_SwapWindow(window_);
    const auto swap_end = std::chrono::steady_clock::now();
    if (swapped && !redraw_only_ && live_->fps_counter) fps_.shown(swap_end);
    const auto swap_us = std::chrono::duration<double, std::micro>(swap_end - swap_start).count();
    const auto show_us = std::chrono::duration<double, std::micro>(swap_end - show_start).count();
    if (!menu && !redraw_only_ && live_->frame_pacing.active()) {
        if (swapped) {
            pacing_totals_.swap_us += swap_us;
            pacing_totals_.show_us += show_us;
            pacing_totals_.game_cpu_us = live_->game_cpu_us ? static_cast<double>(live_->game_cpu_us()) : 0.0;
            pacing_totals_.drawing_cpu_us = static_cast<double>(host_thread_cpu_us());
            live_->frame_pacing.presented(swap_end, interpolated, pacing_totals_);
        } else {
            ++pacing_totals_[interpolated ? PacingEvent::InterpolatedSwapFailed : PacingEvent::NonInterpolatedSwapFailed];
        }
    }
    cost_.swap_us += swap_us;
    cost_.show_us += show_us;
    ++cost_.shows;
    ++shown_;
}

void GlBackend::finish_flip() {
    live_->quest_hud.store(hud_.finish_flip(frame_), std::memory_order_relaxed);
    ++frame_;
    hd_text_->poll(frame_);
    // The next flip's (the window or the setting may have changed).
    hud_.set_wide_aspect(live_->wide_aspect.load(std::memory_order_relaxed), live_->view_aspect.load(std::memory_order_relaxed));
    hud_.set_display(live_->screen_display->load(std::memory_order_relaxed));
    tape_.clear();
    touched_.clear();
    cameras_.clear();
    camera_ = kNoCamera;
    draw_uses_.clear();
    for (auto i = retired_textures_.begin(); i != retired_textures_.end();) {
        if (i->first + 4 < frame_) {
            gl_.DeleteTextures(1, &i->second);
            i = retired_textures_.erase(i);
        } else {
            ++i;
        }
    }

    seen_v_ = nullptr;
    pack_uploads_ = 0;
    trim_pack_memory();
    replacer_->log_counters(frame_, pack_replaced_, pack_images_.size(), pack_reused_, pack_bytes_);

    // Forget textures not used for a while.
    if ((frame_ & 255u) == 0) {
        for (auto i = textures_.begin(); i != textures_.end();) {
            if (i->second.last_use + 600 < frame_) {
                if (i->second.shown.empty()) gl_.DeleteTextures(1, &i->second.texture); // a pack image's stays with it
                i = textures_.erase(i);
            } else {
                ++i;
            }
        }
        std::erase_if(palettes_, [&](const auto &p) {
            return std::none_of(p.second.begin(), p.second.end(), [&](std::uint64_t k) { return textures_.count(k) != 0; });
        });
    }
}

void GlBackend::ensure_slot(Slot &slot, GLsizei w, GLsizei h) {
    if (slot.fbo != 0 && slot.width == w && slot.height == h) return;
    if (slot.fbo != 0) {
        gl_.DeleteFramebuffers(1, &slot.fbo);
        gl_.DeleteTextures(1, &slot.texture);
    }
    gl_.GenTextures(1, &slot.texture);
    gl_.BindTexture(GL_TEXTURE_2D, slot.texture);
    gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    set_texture_params(true, true, true);
    gl_.GenFramebuffers(1, &slot.fbo);
    gl_.BindFramebuffer(GL_FRAMEBUFFER, slot.fbo);
    gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, slot.texture, 0);
    slot.width = w;
    slot.height = h;
    previous_valid_ = false; // the older picture, if it was this slot, is gone
}

namespace {

// How far (PSP pixels) a vertex may move between two flips and still be taken as the same point: beyond that it is
// a cut, an object appearing, or a different thing drawn in the same place.
constexpr float kMaxMove = 32.0f;

// Texture coordinates travel with a point of the mesh, so two vertices that are the same point have the same ones
// (up to a small tolerance); when they differ the pairing is wrong, or the texture is animated.
constexpr float kMaxUvChange = 0.01f;

bool clearing(const DrawSetup &s) { return (key_reg(s.key, kClearMode) & 1u) != 0; }

// Draw state compared register by register, except the draw buffer address.
bool same_state(const DrawKey &a, const DrawKey &b) {
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (i < kStateRegs.size() && kStateRegs[i] == kFramebufPtr) continue; // the draw buffer alternates every flip
        // Nor the count of palette loads: the game loads them again every flip (text, name tags, icons), so it never
        // matched and such 2D stood still between flips, then jumped. A palette of other colors is another texture.
        if (i == kStateRegs.size()) continue;
        if (a[i] != b[i]) return false;
    }
    return true;
}

// The same on-screen thing in two flips: same draw state (texture, blending...; the game alternates two draw buffers,
// so which one it went to does not count), same texture object (a texture whose content changed is another one, see
// texture_for) and the same number of vertices.
bool same_batch(const TapeEntry &a, const TapeEntry &b) {
    return a.vertices.size() == b.vertices.size() && a.setup.through == b.setup.through &&
           same_state(a.setup.key, b.setup.key) && a.setup.texture == b.setup.texture && a.setup.uv_xform[0] == b.setup.uv_xform[0] &&
           a.setup.uv_xform[1] == b.setup.uv_xform[1] && a.setup.uv_xform[2] == b.setup.uv_xform[2] &&
           a.setup.uv_xform[3] == b.setup.uv_xform[3];
}

// Screen-space (2D) triangles move rigidly: a sprite slides, it does not stretch. Only such triangles, whose texture
// coordinates stayed the same too, are placed between their two positions.
constexpr float kMaxRigidSkew = 1.5f;

enum class Move { Still, Blend, Refuse };

Move classify_triangle(const GpuVertex *before, const GpuVertex *now) {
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
void blend_vertices(const std::vector<GpuVertex> &before, std::span<GpuVertex> out, float t) {
    for (std::size_t i = 0; i + 2 < out.size(); i += 3) {
        if (classify_triangle(&before[i], &out[i]) != Move::Blend) continue;
        for (std::size_t k = 0; k < 3; ++k) {
            out[i + k].x = before[i + k].x + (out[i + k].x - before[i + k].x) * t;
            out[i + k].y = before[i + k].y + (out[i + k].y - before[i + k].y) * t;
        }
    }
}

// Pairs the 2D batches of this flip with the previous flip's (looking ahead a few batches) and measures how much of the
// textured 2D content changed in a way an in-between picture cannot show: sprites that appeared, vanished or jumped.
// The previous picture is the base of every in-between picture, so such sprites would show twice for a moment (item
// icons of a list, text). Returns that count in sprites; `partner` gets, per batch of `now`, its pair or -1.
std::size_t analyze_2d(const std::vector<TapeEntry> &now, const std::vector<TapeEntry> &before, std::vector<int> &partner) {
    partner.assign(now.size(), -1);
    std::vector<bool> used(before.size(), false);
    std::size_t next = 0, changed = 0;
    // Looking ahead counts the 2D batches only: the 3D before them (hundreds in a scene) would leave the 2D of the HUD
    // and the name tags without a partner.
    for (std::size_t i = 0; i < now.size(); ++i) {
        const TapeEntry &e = now[i];
        if (!e.setup.through) continue;
        while (next < before.size() && !before[next].setup.through) ++next;
        std::size_t j = next;
        for (std::size_t look = 0; look < 4 && j < before.size(); ++j) {
            if (!before[j].setup.through) continue;
            if (same_batch(e, before[j])) {
                partner[i] = static_cast<int>(j);
                used[j] = true;
                next = j + 1;
                break;
            }
            ++look;
        }
    }
    for (std::size_t i = 0; i < now.size(); ++i) {
        const TapeEntry &e = now[i];
        if (!e.setup.through || clearing(e.setup) || e.setup.texture == 0) continue;
        if (partner[i] < 0) {
            changed += e.vertices.size() / 6;
            continue;
        }
        const TapeEntry &b = before[static_cast<std::size_t>(partner[i])];
        std::size_t refused = 0;
        for (std::size_t v = 0; v + 2 < e.vertices.size(); v += 3) {
            refused += classify_triangle(&b.vertices[v], &e.vertices[v]) == Move::Refuse ? 1u : 0u;
        }
        changed += (refused + 1) / 2;
    }
    for (std::size_t j = 0; j < before.size(); ++j) {
        const TapeEntry &b = before[j];
        if (!used[j] && b.setup.through && !clearing(b.setup) && b.setup.texture != 0) changed += b.vertices.size() / 6;
    }
    return changed;
}

// More changed sprites than this, in a flip that does not clear the screen, and the flip is shown as the game drew it
// (menus, item lists, dialogs over the previous picture). A flip that clears the colors first (every 3D scene, with
// its HUD) draws everything again over nothing, so the previous picture cannot show through and nothing is skipped.
constexpr std::size_t kMaxChangedSprites = 6;

bool clears_screen(const std::vector<TapeEntry> &batches) {
    for (const TapeEntry &e : batches) {
        const std::uint32_t mode = key_reg(e.setup.key, kClearMode);
        if ((mode & 1u) != 0 && (mode & 0x100u) != 0) return true; // clear mode with the color buffer
    }
    return false;
}

bool nearly_equal(float a, float b) { return std::fabs(a - b) <= 1e-3f * std::max(1.0f, std::fabs(a)); }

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

} // namespace

// Moves a recorded 3D batch to phase `t` between the previous flip and this one, with `cameras` the cameras at that
// phase. Each triangle is placed again as a whole, or left where it was drawn when one of its points cannot be (no
// camera, behind the camera).
void GlBackend::place_again(const TapeEntry &entry, const std::vector<Camera> &cameras, std::span<GpuVertex> vertices,
                            float t) const {
    if (entry.origins.size() != vertices.size()) return;
    for (std::size_t i = 0; i + 2 < vertices.size(); i += 3) {
        GpuVertex placed[3];
        bool ok = true;
        for (std::size_t k = 0; k < 3 && ok; ++k) {
            const Origin &o = entry.origins[i + k];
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

// Interpolation v2: the batch's triangles before clipping, each moved by its draw's transform at this moment
// (v2_transforms_), clipped against the near plane, dropped when a point leaves the GE's space (guard_band), and placed on
// the screen through its draw's viewport, as Ge::draw_triangle does for the flip itself.
// Interpolation v2, once a flip: per draw what its transform needs whatever the moment, and the shown picture's 3D
// batches cut into shares of about the same number of triangles.
void GlBackend::prepare_v2(const std::vector<TapeEntry> &now, const std::vector<TapeEntry> &before) {
    v2_prepared_ = true;
    const std::vector<interpolation::DrawSummary> &newer = summaries_before_;
    // Each draw's triangles in both flips, in drawing order (a draw's triangles follow one another across batches).
    // Only the skinned draws' triangles are read (same_points, place_v2); the rest stay empty.
    const auto triangles_of = [](const std::vector<TapeEntry> &batches) {
        std::size_t count = 0;
        for (const TapeEntry &e : batches) count += e.setup.through ? 0u : e.raw.size();
        return count;
    };
    v2_old_tris_.assign(triangles_of(before), nullptr);
    v2_old_first_.assign(v2_older_.size(), 0);
    v2_old_count_.assign(v2_older_.size(), 0);
    std::size_t ordinal = 0;
    for (const TapeEntry &e : before) {
        if (e.setup.through) continue;
        const RawTriangle *tri = e.raw.data();
        for (const RawRun &run : e.runs) {
            if (run.draw < v2_older_.size()) {
                if (v2_old_count_[run.draw] == 0) v2_old_first_[run.draw] = ordinal;
                v2_old_count_[run.draw] += run.count;
                if (v2_older_[run.draw].skinned) {
                    for (std::uint32_t k = 0; k < run.count; ++k) v2_old_tris_[ordinal + k] = tri + k;
                }
                ordinal += run.count;
            }
            tri += run.count;
        }
    }
    v2_new_first_.assign(newer.size(), 0);
    v2_new_count_.assign(newer.size(), 0);
    v2_batch_ordinal_.assign(now.size(), 0);
    v2_new_tris_.assign(triangles_of(now), nullptr);
    ordinal = 0;
    for (std::size_t i = 0; i < now.size(); ++i) {
        v2_batch_ordinal_[i] = ordinal;
        if (now[i].setup.through) continue;
        const RawTriangle *tri = now[i].raw.data();
        for (const RawRun &run : now[i].runs) {
            if (run.draw < newer.size()) {
                if (v2_new_count_[run.draw] == 0) v2_new_first_[run.draw] = ordinal;
                v2_new_count_[run.draw] += run.count;
                if (newer[run.draw].skinned) {
                    for (std::uint32_t k = 0; k < run.count; ++k) v2_new_tris_[ordinal + k] = tri + k;
                }
            }
            ordinal += run.count;
            tri += run.count;
        }
    }
    v2_draws_.resize(newer.size()); // only the needed draws are read, and each is written whole below
    std::vector<std::uint8_t> needed(newer.size(), 0);
    v2_chunks_.clear();
    v2_first_chunk_.assign(now.size(), 0);
    constexpr std::size_t kChunk = 768;
    for (std::size_t i = 0; i < now.size(); ++i) {
        const TapeEntry &e = now[i];
        v2_first_chunk_[i] = v2_chunks_.size();
        if (e.setup.through || !e.raw_complete) continue;
        for (const RawRun &run : e.runs) {
            if (run.draw < needed.size()) needed[run.draw] = 1;
        }
        for (std::size_t from = 0; from < e.raw.size(); from += kChunk) v2_chunks_.push_back({i, from, std::min(e.raw.size(), from + kChunk)});
    }
    v2_chunk_out_.resize(v2_chunks_.size());
    v2_needed_.clear();
    for (std::size_t n = 0; n < newer.size(); ++n) {
        if (needed[n] != 0) v2_needed_.push_back(static_cast<std::uint32_t>(n));
    }
    // Which draws moved as many others did (the scenery, which moved only with the camera): those, and only those,
    // follow their own motion's arc (V2Draw::rigid). A monster or a hunter moved its own way and keeps its own motion
    // blended under the camera's, so it does not swing off its path while the camera turns.
    // Meshes drawn more than once in a flip (instances): only their skinned draws can be paired with another model.
    const std::vector<interpolation::DrawSummary> *flips[2] = {&newer, &v2_older_};
    for (std::size_t f = 0; f < 2; ++f) {
        v2_key_draws_[f].reset(flips[f]->size());
        for (const interpolation::DrawSummary &d : *flips[f]) {
            if (d.eligible && d.skinned) ++v2_key_draws_[f][d.key_hash];
        }
    }
    v2_motion_key_.assign(newer.size(), 0);
    v2_object_.assign(newer.size(), 0);
    crew_.run(v2_needed_.size(), 64, [&](std::size_t first, std::size_t last) {
        for (std::size_t k = first; k < last; ++k) {
            const std::uint32_t n = v2_needed_[k];
            const std::int32_t o = n < v2_older_of_.size() ? v2_older_of_[n] : -1;
            if (o < 0 || static_cast<std::size_t>(o) >= v2_older_.size()) continue;
            const interpolation::DrawSummary &from = v2_older_[static_cast<std::size_t>(o)], &to = summaries_before_[n];
            const interpolation::Matrix before = interpolation::multiply(from.view, from.world);
            const interpolation::Matrix after = interpolation::multiply(to.view, to.world);
            interpolation::Matrix before_inverse{};
            if (!interpolation::affine_inverse(before, before_inverse)) continue;
            const interpolation::Matrix m = interpolation::multiply(after, before_inverse);
            // The motion as where it takes two points ahead of the eye, to the nearest unit (as the camera vote's
            // tolerance): the same motion found from different objects' matrices gives the same key.
            std::uint64_t key = 1469598103934665603ull;
            for (const std::array<float, 3> &p : {std::array<float, 3>{0, 0, -150}, std::array<float, 3>{0, 150, -800}}) {
                for (std::size_t r = 0; r < 3u; ++r) {
                    const float v = m[r] * p[0] + m[4u + r] * p[1] + m[8u + r] * p[2] + m[12u + r];
                    key = (key ^ static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(v)))) * 1099511628211ull;
                }
            }
            v2_motion_key_[n] = key;
            // An object is one pair of eye matrices, however many draws share it (as in the camera vote).
            std::uint64_t object = 1469598103934665603ull;
            for (const interpolation::Matrix *e : {&before, &after}) {
                for (const float f : *e) object = (object ^ std::bit_cast<std::uint32_t>(f)) * 1099511628211ull;
            }
            v2_object_[n] = object;
        }
    });
    v2_objects_.reset(v2_needed_.size());
    v2_motion_count_.reset(v2_needed_.size());
    for (const std::uint32_t n : v2_needed_) {
        if (v2_object_[n] != 0 && v2_objects_[v2_object_[n]]++ == 0) ++v2_motion_count_[v2_motion_key_[n]];
    }
    crew_.run(v2_needed_.size(), 64, [&](std::size_t first, std::size_t last) {
        for (std::size_t k = first; k < last; ++k) prepare_v2_draw(v2_needed_[k]);
    });
}

// Whether a skinned draw of a mesh drawn more than once and its partner are the same model, point for point: no point
// moves more than half the piece's size in one flip. Freedom draws a herd or a crowd from one mesh; a piece paired with the same piece of
// another animal or villager would blend each point from one to the other (long thin triangles across the picture).
// Such a draw is then not blended point by point: it moves as a whole.
bool GlBackend::same_points(const V2Draw &d, std::size_t count) const {
    if (d.old_first + count > v2_old_tris_.size() || d.new_first + count > v2_new_tris_.size()) return false;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    float moved = 0.0f; // the largest move, squared
    for (std::size_t k = 0; k < count; ++k) {
        if (v2_new_tris_[d.new_first + k] == nullptr || v2_old_tris_[d.old_first + k] == nullptr) return false;
        const RawTriangle &now = *v2_new_tris_[d.new_first + k], &then = *v2_old_tris_[d.old_first + k];
        for (int i = 0; i < 3; ++i) {
            const float *a = now.v[i].world, *b = then.v[i].world;
            float dist = 0.0f;
            for (int row = 0; row < 3; ++row) {
                const float now_at = d.back[row] * a[0] + d.back[4 + row] * a[1] + d.back[8 + row] * a[2] + d.back[12 + row];
                const float then_at = d.back_old[row] * b[0] + d.back_old[4 + row] * b[1] + d.back_old[8 + row] * b[2] + d.back_old[12 + row];
                lo[row] = std::min(lo[row], now_at);
                hi[row] = std::max(hi[row], now_at);
                dist += (now_at - then_at) * (now_at - then_at);
            }
            moved = std::max(moved, dist);
        }
    }
    float size = 0.0f; // the model's size, squared (the diagonal of its box)
    for (int row = 0; row < 3; ++row) size += (hi[row] - lo[row]) * (hi[row] - lo[row]);
    return moved <= std::max(0.25f * size, 1.0f);
}

// An animated model whose own transform turned more than a quarter turn in one flip. Freedom Unite turns a hunter who
// stops and runs back by 180 degrees in one frame, and plays an animation that starts facing the other way: on the
// screen the hunter hardly moves. Blended in the model, every point went through the middle of the body and the hunter
// was a thin strip in the in-between pictures (issue #245). The points are then blended where they are in the world, as
// the older camera saw them, and follow the camera. A model that did turn that far on the screen is not blended: there
// is no path to follow between the two poses, so it is shown in its new one.
void GlBackend::turn_about(V2Draw &out, const interpolation::DrawSummary &now, const interpolation::DrawSummary &then,
                           std::size_t count) const {
    constexpr float kQuarterTurn = 90.0f;
    if (interpolation::rotation_angle_degrees(out.older_eye, out.own) <= kQuarterTurn) return;
    const interpolation::Matrix back = v2_camera_.valid ? interpolation::multiply(v2_camera_.inverse, now.view) : now.view;
    if (out.deform) {
        // How far a point is from where it was, squared, with each flip's points taken to one space.
        const auto gap = [](const interpolation::Matrix &a, const float *p, const interpolation::Matrix &b, const float *q) {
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
            const RawTriangle *a = v2_new_tris_[out.new_first + k], *b = v2_old_tris_[out.old_first + k];
            if (a == nullptr || b == nullptr) continue;
            for (int i = 0; i < 3; ++i) {
                in_model += gap(out.back, a->v[i].world, out.back_old, b->v[i].world);
                in_world += gap(back, a->v[i].world, then.view, b->v[i].world);
            }
        }
        out.deform = in_world < in_model;
    }
    interpolation::Matrix same{};
    same[0] = same[5] = same[10] = same[15] = 1.0f;
    out.older_eye = out.own = same; // both in the older camera's eye space: only the camera and the points move
    out.rigid = false;
    out.back = back;
    out.back_old = then.view;
}

void GlBackend::prepare_v2_draw(std::uint32_t n) {
    {
        const interpolation::DrawSummary &d = summaries_before_[n];
        V2Draw &out = v2_draws_[n];
        out = V2Draw{};
        out.fixed = interpolation::multiply(d.projection, d.view); // as drawn
        const interpolation::Matrix eye = interpolation::multiply(d.view, d.world);
        interpolation::Matrix eye_inverse{};
        if (!interpolation::affine_inverse(eye, eye_inverse)) return;
        // A point in the world (after the world matrix) is in eye space through the view; there, eye_inverse takes it
        // back to the model.
        out.back = interpolation::multiply(eye_inverse, d.view);
        out.projection_new = d.projection;
        const std::int32_t o = n < v2_older_of_.size() ? v2_older_of_[n] : -1;
        if (o >= 0 && static_cast<std::size_t>(o) < v2_older_.size()) {
            const interpolation::DrawSummary &from = v2_older_[static_cast<std::size_t>(o)];
            out.older_eye = interpolation::multiply(from.view, from.world);
            out.projection_old = from.projection;
            const std::size_t oi = static_cast<std::size_t>(o);
            interpolation::Matrix older_inverse{};
            if (d.skinned && v2_new_count_[n] > 0 && v2_new_count_[n] == v2_old_count_[oi] &&
                interpolation::affine_inverse(out.older_eye, older_inverse)) {
                out.deform = true;
                out.old_first = v2_old_first_[oi];
                out.new_first = v2_new_first_[n];
                out.back_old = interpolation::multiply(older_inverse, from.view);
                // A mesh drawn once in both flips has its partner for certain (the hunter's pieces); instances of one
                // mesh (a herd) are checked point for point.
                if (v2_key_draws_[0].count(d.key_hash) > 1u || v2_key_draws_[1].count(d.key_hash) > 1u)
                    out.deform = same_points(out, v2_new_count_[n]);
            }
            if (out.older_eye == eye) {
                // Fixed in eye space (interpolation::blend_eye keeps it): at most the projection changes.
                if (from.projection == d.projection && !out.deform) return;
                out.kind = V2Draw::kStill;
                out.own = eye;
                return;
            }
            out.kind = V2Draw::kBlend;
            // Its own arc only for scenery: a motion several objects share (v2_motion_count_).
            constexpr std::uint32_t kScenery = 6;
            out.rigid = v2_motion_count_.count(v2_motion_key_[n]) >= kScenery &&
                        interpolation::rigid_between(out.older_eye, eye, out.motion);
            // The newer transform as the older camera would have seen it (interpolation::blend_eye).
            out.own = v2_camera_.valid ? interpolation::multiply(v2_camera_.inverse, eye) : eye;
            if (d.skinned) turn_about(out, d, from, v2_new_count_[n]);
        } else if (v2_camera_.valid && d.eligible) {
            // No partner (drawn only in this flip): it moves with the camera only.
            out.kind = V2Draw::kFollow;
            out.own = interpolation::multiply(v2_camera_.inverse, eye);
        }
    }
}

void GlBackend::place_v2(std::size_t batch, const TapeEntry &entry, std::size_t from, std::size_t to,
                         std::vector<GpuVertex> &out) const {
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
    out.reserve((to - from) * 3);
    const gpu::GuardBand band = guard_band();
    for (std::size_t k = from; k < to; ++k) {
        const RawTriangle &tri = entry.raw[k];
        if (tri.draw >= v2_transforms_.size() || tri.draw >= viewports_now_.size()) continue;
        const interpolation::Matrix &m = v2_transforms_[tri.draw];
        const std::array<float, 8> &vp = viewports_now_[tri.draw];
        float cx[3], cy[3], cz[3], cw[3];
        bool all_in = true;
        const V2Draw &draw = v2_draws_[tri.draw];
        const RawTriangle *was = nullptr;
        if (draw.deform) {
            const std::size_t index = v2_batch_ordinal_[batch] + k - draw.new_first;
            if (draw.old_first + index < v2_old_tris_.size()) was = v2_old_tris_[draw.old_first + index];
        }
        for (int i = 0; i < 3; ++i) {
            const RawVertex &r = tri.v[i];
            float x = r.world[0], y = r.world[1], z = r.world[2];
            if (was != nullptr) {
                // Both points in the model, blended, then on through this moment's eye and projection.
                const interpolation::Matrix &bn = draw.back, &bo = draw.back_old;
                const float *w = was->v[i].world;
                float model[3];
                for (int row = 0; row < 3; ++row) {
                    const float now_at = bn[row] * x + bn[4 + row] * y + bn[8 + row] * z + bn[12 + row];
                    const float then_at = bo[row] * w[0] + bo[4 + row] * w[1] + bo[8 + row] * w[2] + bo[12 + row];
                    model[row] = then_at + (now_at - then_at) * v2_t_;
                }
                const interpolation::Matrix &vt = v2_view_t_[tri.draw];
                cx[i] = vt[0] * model[0] + vt[4] * model[1] + vt[8] * model[2] + vt[12];
                cy[i] = vt[1] * model[0] + vt[5] * model[1] + vt[9] * model[2] + vt[13];
                cz[i] = vt[2] * model[0] + vt[6] * model[1] + vt[10] * model[2] + vt[14];
                cw[i] = vt[3] * model[0] + vt[7] * model[1] + vt[11] * model[2] + vt[15];
                all_in = all_in && cz[i] > -cw[i] && cw[i] > 0.0f;
                continue;
            }
            cx[i] = m[0] * x + m[4] * y + m[8] * z + m[12];
            cy[i] = m[1] * x + m[5] * y + m[9] * z + m[13];
            cz[i] = m[2] * x + m[6] * y + m[10] * z + m[14];
            cw[i] = m[3] * x + m[7] * y + m[11] * z + m[15];
            all_in = all_in && cz[i] > -cw[i] && cw[i] > 0.0f;
        }
        if (all_in) {
            // The common case: in front of the near plane; straight to the screen, or dropped past the guard band.
            GpuVertex g[3];
            bool outside = false;
            for (int i = 0; i < 3 && !outside; ++i) {
                const RawVertex &r = tri.v[i];
                const float inv_w = 1.0f / cw[i];
                const float sx = cx[i] * inv_w * vp[0] + vp[3], sy = cy[i] * inv_w * vp[1] + vp[4];
                outside = !band.holds(sx, sy);
                g[i].x = sx - vp[6];
                g[i].y = sy - vp[7];
                g[i].z = cz[i] * inv_w * vp[2] + vp[5];
                g[i].inv_w = inv_w;
                g[i].u = r.u;
                g[i].v = r.v;
                std::memcpy(g[i].color, r.color, 4);
                std::memcpy(g[i].spec, r.spec, 4);
                g[i].fog = r.fog;
            }
            if (!outside) out.insert(out.end(), g, g + 3);
            continue;
        }
        Clip in[3];
        for (int i = 0; i < 3; ++i) {
            const RawVertex &r = tri.v[i];
            Clip &c = in[i];
            c.x = cx[i];
            c.y = cy[i];
            c.z = cz[i];
            c.w = cw[i];
            c.r = &r;
            c.u = r.u;
            c.v = r.v;
            c.fog = r.fog;
            for (int n = 0; n < 4; ++n) c.color[n] = r.color[n];
            for (int n = 0; n < 3; ++n) c.spec[n] = r.spec[n];
        }
        const auto to_screen = [&](const Clip &c, GpuVertex &g) {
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
        if (outside) continue;
        if (!any_clipped) {
            for (const Clip &c : in) {
                GpuVertex g{};
                to_screen(c, g);
                out.push_back(g);
            }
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
        GpuVertex s[4]{};
        for (int i = 0; i < n; ++i) to_screen(poly[i], s[i]);
        out.push_back(s[0]);
        out.push_back(s[1]);
        out.push_back(s[2]);
        if (n == 4) {
            out.push_back(s[0]);
            out.push_back(s[2]);
            out.push_back(s[3]);
        }
    }
}

void GlBackend::render_between(const RenderTarget &shown, const std::vector<TapeEntry> &now,
                               const std::vector<TapeEntry> &before_batches, const Slot &before_slot, float t) {
    const GLsizei w = static_cast<GLsizei>(shown.width) * scale_, h = static_cast<GLsizei>(shown.height) * scale_;
    if (scratch_.fbo == 0 || scratch_.width != shown.width || scratch_.height != shown.height) {
        if (scratch_.fbo != 0) {
            gl_.DeleteFramebuffers(1, &scratch_.fbo);
            gl_.DeleteTextures(1, &scratch_.color);
            gl_.DeleteTextures(1, &scratch_.depth);
        }
        scratch_ = RenderTarget{};
        scratch_.address = shown.address;
        scratch_.stride = shown.stride;
        scratch_.width = shown.width;
        scratch_.format = shown.format;
        allocate(scratch_, shown.height);
    }
    // Start from the previous picture, with a fresh depth buffer.
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, before_slot.fbo);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, scratch_.fbo);
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    gl_.DepthMask(GL_TRUE);
    gl_.Clear(GL_DEPTH_BUFFER_BIT);

    std::vector<Camera> cameras(flip_.cameras.size());
    for (std::size_t i = 0; i < cameras.size(); ++i) cameras[i] = between(flip_.cameras_before[i], flip_.cameras[i], t);
    using Clock = std::chrono::steady_clock;
    const auto us = [](Clock::time_point from, Clock::time_point to) {
        return std::chrono::duration<double, std::micro>(to - from).count();
    };
    // What each batch costs takes three clock reads, and on some devices a read is slow: only when the log is on.
    static const bool timed = std::getenv("MHF_INTERP_LOG") != nullptr;
    // All the vertices of the picture first (one upload), then the batches draw from ranges of them.
    const auto t_calc = Clock::now();
    // Interpolation v2: the 3D batches are made again from their triangles before clipping, moved with their draw's
    // transforms blended to this moment, then clipped and placed as the GE does (place_v2).
    const bool v2 = v2_enabled_ && v2_ready_ && !summaries_before_.empty();
    interpolation::Matrix camera_at{}; // the camera's motion up to this moment, for the shadows
    interpolation::Matrix scene_motion{}; // how the scenery itself moved, from the flip to this moment
    interpolation::Matrix scene_whole{};  // and over the whole flip, from the one before
    interpolation::Matrix scene_projection{}; // the projection the scenery is drawn with at this moment (a zoom blends it)
    bool scene_moved = false;
    if (v2) {
        if (!v2_prepared_) prepare_v2(now, before_batches);
        v2_t_ = t;
        // The camera's motion this far, once; then each draw's transform, then the triangles, in even shares.
        const interpolation::Matrix camera_t = interpolation::rigid_at(v2_camera_, t);
        camera_at = camera_t;
        v2_transforms_.resize(v2_draws_.size());
        v2_view_t_.resize(v2_draws_.size());
        const auto transforms = [&](std::size_t from, std::size_t to) {
            for (std::size_t k = from; k < to; ++k) {
                const std::uint32_t n = v2_needed_[k];
                const V2Draw &d = v2_draws_[n];
                if (d.kind == V2Draw::kFixed) {
                    v2_transforms_[n] = d.fixed;
                    continue;
                }
                interpolation::Matrix eye_t;
                switch (d.kind) {
                case V2Draw::kStill: eye_t = d.own; break;
                case V2Draw::kFollow: eye_t = interpolation::multiply(camera_t, d.own); break;
                default:
                    if (d.rigid) {
                        eye_t = interpolation::follow_rigid(d.older_eye, d.motion, t);
                        break;
                    }
                    eye_t = interpolation::blend_affine(d.older_eye, d.own, t);
                    if (v2_camera_.valid) eye_t = interpolation::multiply(camera_t, eye_t);
                    break;
                }
                const interpolation::Matrix projection_t =
                    d.kind == V2Draw::kFollow ? d.projection_new : interpolation::blend_linear(d.projection_old, d.projection_new, t);
                const interpolation::Matrix view_t = interpolation::multiply(projection_t, eye_t);
                if (d.deform) v2_view_t_[n] = view_t;
                v2_transforms_[n] = interpolation::multiply(view_t, d.back);
            }
        };
        const auto chunks = [&](std::size_t from, std::size_t to) {
            for (std::size_t k = from; k < to; ++k) {
                const V2Chunk &c = v2_chunks_[k];
                v2_chunk_out_[k].clear();
                place_v2(c.batch, now[c.batch], c.from, c.to, v2_chunk_out_[k]);
            }
        };
        crew_.run(v2_needed_.size(), 128, transforms);
        crew_.run(v2_chunks_.size(), 1, chunks);
        // The shadows must follow the ground as it is drawn in this picture. The camera found by the votes of all the draws can
        // differ from that (in some places monsters or plants outvote it), and the shadows would slide over the ground and back.
        // A single piece can be wrong too (a thing that moves, or a piece paired with its neighbour), so the biggest pieces vote,
        // by their triangles, standing still included. Everything built on the ground moves alike. Only for the shadows.
        if (live_->shadow.load(std::memory_order_relaxed)) {
        v2_scene_votes_.clear();
        for (const std::uint32_t n : v2_needed_) {
            // Not an effect of the game's effects' layers: a monster's stream of fire, bigger than any piece of the ground, outvoted it
            // and every shadow of the zone shook with the fire in the in-between pictures.
            const std::uint32_t layer = summaries_before_[n].layer;
            const bool effect = layer != gpu::DrawInfo::kNoLayer && layer >= 6u;
            if (!summaries_before_[n].skinned && !effect && n < v2_new_count_.size() && v2_new_count_[n] != 0) v2_scene_votes_.push_back(n);
        }
        const std::size_t voters = std::min<std::size_t>(v2_scene_votes_.size(), 48u);
        std::partial_sort(v2_scene_votes_.begin(), v2_scene_votes_.begin() + static_cast<std::ptrdiff_t>(voters), v2_scene_votes_.end(),
                          [&](std::uint32_t x, std::uint32_t y) { return v2_new_count_[x] > v2_new_count_[y]; });
        struct SceneVote {
            interpolation::Matrix at, whole, projection;
            std::size_t weight;
            bool ok;
        };
        std::vector<SceneVote> votes(voters);
        for (std::size_t i = 0; i < voters; ++i) {
            const std::uint32_t n = v2_scene_votes_[i];
            const V2Draw &d = v2_draws_[n];
            const interpolation::DrawSummary &summary = summaries_before_[n];
            const interpolation::Matrix eye = interpolation::multiply(summary.view, summary.world);
            interpolation::Matrix eye_t = eye, eye_inverse{}, older_inverse{};
            if (d.kind == V2Draw::kFollow) eye_t = interpolation::multiply(camera_t, d.own);
            if (d.kind == V2Draw::kBlend) { // as place_v2 draws it: scenery on its own arc, whatever camera the votes found
                eye_t = d.rigid ? interpolation::follow_rigid(d.older_eye, d.motion, t) : interpolation::blend_affine(d.older_eye, d.own, t);
                if (!d.rigid && v2_camera_.valid) eye_t = interpolation::multiply(camera_t, eye_t);
            }
            SceneVote &v = votes[i];
            v.weight = v2_new_count_[n];
            v.ok = interpolation::affine_inverse(eye, eye_inverse);
            if (!v.ok) continue;
            v.at = interpolation::multiply(eye_t, eye_inverse);
            v.whole = interpolation::multiply(eye, eye_inverse);
            if (d.kind == V2Draw::kFollow) v.whole = interpolation::rigid_at(v2_camera_, 1.0f);
            if (d.kind == V2Draw::kBlend && interpolation::affine_inverse(d.older_eye, older_inverse)) {
                v.whole = interpolation::multiply(eye, older_inverse);
            }
            // As place_v2 draws it.
            v.projection = d.kind == V2Draw::kFixed || d.kind == V2Draw::kFollow
                               ? d.projection_new
                               : interpolation::blend_linear(d.projection_old, d.projection_new, t);
        }
        const auto same = [](const interpolation::Matrix &p, const interpolation::Matrix &q) {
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
        for (std::size_t i = 0; i < voters; ++i) {
            if (!votes[i].ok) continue;
            std::size_t weight = 0;
            for (std::size_t j = 0; j < voters; ++j) {
                if (votes[j].ok && same(votes[i].at, votes[j].at)) weight += votes[j].weight;
            }
            if (weight > best_weight) {
                best_weight = weight;
                scene_motion = votes[i].at;
                scene_whole = votes[i].whole;
                scene_projection = votes[i].projection;
                scene_moved = true;
            }
        }
        } // the shadows
    }
    // Where each batch's vertices go, then the vertices: that writes disjoint ranges of the staging buffer and only reads
    // the rest, so it is shared between a few threads.
    ranges_.assign(now.size(), Range{});
    v2_chunk_at_.resize(v2_chunks_.size());
    std::size_t total = 0;
    for (std::size_t i = 0; i < now.size(); ++i) {
        const TapeEntry &entry = now[i];
        ranges_[i].first = total;
        if (v2 && !entry.setup.through && entry.raw_complete) {
            for (std::size_t k = v2_first_chunk_[i]; k < v2_chunks_.size() && v2_chunks_[k].batch == i; ++k) {
                v2_chunk_at_[k] = total;
                total += v2_chunk_out_[k].size();
            }
        } else {
            total += entry.vertices.size();
        }
        ranges_[i].count = total - ranges_[i].first;
    }
    staging_.resize(total);
    const auto place_batches = [&](std::size_t from, std::size_t to) {
        for (std::size_t i = from; i < to; ++i) {
            const TapeEntry &entry = now[i];
            const std::span<GpuVertex> vertices(staging_.data() + ranges_[i].first, ranges_[i].count);
            if (v2 && !entry.setup.through && entry.raw_complete) {
                for (std::size_t k = v2_first_chunk_[i]; k < v2_chunks_.size() && v2_chunks_[k].batch == i; ++k) {
                    std::copy(v2_chunk_out_[k].begin(), v2_chunk_out_[k].end(), staging_.begin() + static_cast<std::ptrdiff_t>(v2_chunk_at_[k]));
                }
            } else {
                std::copy(entry.vertices.begin(), entry.vertices.end(), vertices.begin());
            }
            if (entry.setup.through) {
                const int partner = i < flip_.partner.size() ? flip_.partner[i] : -1;
                if (partner >= 0 && !clearing(entry.setup)) {
                    blend_vertices(before_batches[static_cast<std::size_t>(partner)].vertices, vertices, t);
                }
            } else if (!(v2 && entry.raw_complete)) {
                place_again(entry, cameras, vertices, t);
            }
            if (entry.setup.overlay_stretch != 1.0f && !entry.setup.through) {
                for (GpuVertex &v : vertices) v.x = 240.0f + (v.x - 240.0f) * entry.setup.overlay_stretch;
            }
        }
    };
    crew_.run(now.size(), 8, place_batches);
    const auto t_upload = Clock::now();
    gl_.BindBuffer(GL_ARRAY_BUFFER, vbo_);
    gl_.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(staging_.size() * sizeof(GpuVertex)), staging_.data(),
                   GL_STREAM_DRAW);
    const auto calc_us = us(t_calc, t_upload);
    cost_.calc_us += calc_us;
    if (live_->frame_pacing.active()) pacing_totals_.interpolation_vertices_us += calc_us;
    cost_.upload_us += us(t_upload, Clock::now());
    // Projected shadows, as in the flip's own picture: once, after the 3D scene and before the 2D drawing over it. The flip's
    // map holds while at most one newer one was drawn (there are two).
    bool shadow_pending = flip_.shadow.valid && shadow_ready_ && live_->shadow.load(std::memory_order_relaxed) &&
                          shadow_->generation() - flip_.shadow.generation < 2u;
    bool scene_drawn = false;
    const bool smaa_target = scratch_.width >= 480u && scratch_.width <= 512u &&
                             scratch_.height >= 272u && scratch_.height <= 274u;
    bool smaa_pending = live_->smaa.load(std::memory_order_relaxed) && smaa_target;
    bool smaa_scene_drawn = false;
    if (between_checks_flip_ != between_flip_ || between_checks_.size() != now.size()) {
        between_checks_.assign(now.size(), 0);
        between_checks_flip_ = between_flip_;
    }
    forget_state();
    for (std::size_t i = 0; i < now.size(); ++i) {
        if (ranges_[i].count == 0) continue;
        if (shadow_pending && (key_reg(now[i].setup.key, kClearMode) & 1u) == 0) {
            const bool haze = shadow_->is_haze(shadow_batch(now[i].setup), std::span<const GpuVertex>(now[i].vertices));
            if (!now[i].setup.through && !haze) {
                if ((key_reg(now[i].setup.key, kZTestEnable) & 1u) != 0 && (key_reg(now[i].setup.key, kZWriteDisable) & 1u) == 0) {
                    scene_drawn = true;
                }
            } else if (scene_drawn) {
                shadow_pending = false;
                forget_state();
                // A fixed point has the eye coordinates v_t = C * v_flip, with C = (the camera's motion up to t) * (its motion
                // over the whole flip, undone): the pixel looks up the map through v_flip = C^-1 * v_t.
                float eye_to_map[12] = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
                if (v2 && (scene_moved || v2_camera_.valid)) {
                    const interpolation::Matrix c = scene_moved ? scene_motion : interpolation::multiply(camera_at, v2_camera_.inverse);
                    for (int k = 0; k < 3; ++k) {
                        for (int j = 0; j < 3; ++j) eye_to_map[3 * k + j] = c[static_cast<std::size_t>(4 * k + j)];
                        eye_to_map[9 + k] = c[static_cast<std::size_t>(12 + k)];
                    }
                }
                // The player moves between flips: its small map is drawn again with it where it is at this moment, from the same
                // points of the flip before, brought into this flip's eye space. Everything else stays as the flip mapped it.
                if (v2 && (scene_moved || v2_camera_.valid) && flip_.shadow.player_half > 0.0f) {
                    // By the same motion as the rest of the shadows, or the hunter's would jump between its two places.
                    const interpolation::Matrix motion = scene_moved ? scene_whole : interpolation::rigid_at(v2_camera_, 1.0f);
                    shadow::MapGeometry between;
                    if (shadow_->player_between(flip_.shadow, motion, t, between)) draw_shadow_map(flip_.shadow, between, true);
                }
                // A camera that zooms changes its projection: each pixel's point is found with the one it was drawn with.
                const auto &q = scene_projection;
                const float proj_t[6] = {q[0], q[5], q[10], q[11], q[14], q[15]};
                apply_shadow(scratch_, flip_.shadow, eye_to_map, scene_moved ? proj_t : nullptr);
                gl_.BindVertexArray(vao_);
                gl_.BindBuffer(GL_ARRAY_BUFFER, vbo_);
                have_state_ = false;
            }
        }
        if (smaa_pending && (key_reg(now[i].setup.key, kClearMode) & 1u) == 0) {
            if (!now[i].setup.through) {
                smaa_scene_drawn = true;
            } else if (smaa_scene_drawn) {
                smaa_pending = false;
                forget_state();
                apply_smaa(scratch_);
            }
        }
        const auto t_state = timed ? Clock::now() : Clock::time_point{};
        emit_state(now[i].setup, scratch_);
        // Whether it is an effect: worked out the first time this flip's batch is drawn, then kept for its other pictures.
        std::uint8_t &checked = between_checks_[i];
        if ((checked & 2u) == 0u) {
            checked = 2u;
            if (shadow_effect(now[i].setup, staging_.data() + ranges_[i].first, ranges_[i].count)) checked |= 1u;
        }
        const bool effect = (checked & 1u) != 0u;
        if (effect) send(kSentDepthMask, {0u}, [&] { gl_.DepthMask(GL_FALSE); });
        const auto t_draw = timed ? Clock::now() : Clock::time_point{};
        draw_range(ranges_[i].first, ranges_[i].count);
        if (!timed) continue;
        cost_.state_us += us(t_state, t_draw);
        cost_.draw_us += us(t_draw, Clock::now());
    }
    finish_run();
    if (sent_known_[kSentDepthMask] && sent_[kSentDepthMask][0] == 0u) gl_.DepthMask(GL_TRUE);
    if (smaa_pending && smaa_scene_drawn) {
        apply_smaa(scratch_);
    }
    ++cost_.pictures;
    ++pacing_totals_[PacingEvent::Generated];
    cost_.batches += now.size();
    cost_.vertices += staging_.size();
    have_state_ = false;
}

// Where the shown picture is between the previous flip (0) and this one (1) at `when`. Pictures run one step behind
// the game: the first one, drawn as the flip arrives, is already one step in, and the flip's own picture is due one
// step before the next flip is.
float GlBackend::phase_at(std::chrono::steady_clock::time_point when) const {
    double elapsed = std::chrono::duration<double>(when - pacing_.start).count();
    const double interval = std::chrono::duration<double>(pacing_.interval).count();
    const double step = std::chrono::duration<double>(pacing_.step).count();
    if (interval <= 0.0 || step <= 0.0) return 1.0f;
    // A picture always sits exactly on the slot nearest to the moment it is drawn: steady motion moves in whole shares
    // of a flip's move, also when a busy GE made it late (it is shown at its slot instead of being dropped).
    elapsed = std::round(elapsed / step) * step;
    return static_cast<float>(std::clamp((elapsed + step) / interval, 0.0, 1.0));
}

void GlBackend::show_final() {
    pacing_.active = false;
    picture_aspect_ = flip_.aspect;
    show(flip_.final_texture, flip_.uv_max[0], flip_.uv_max[1]);
}

void GlBackend::show_between(float phase) {
    RenderTarget shown;
    shown.address = flip_.address;
    shown.width = flip_.width;
    shown.height = flip_.height;
    shown.stride = flip_.stride;
    shown.format = flip_.format;
    render_between(shown, *flip_.now, flip_.before, slots_[flip_.before_slot], phase);
    picture_aspect_ = flip_.aspect;
    show(scratch_.color, flip_.uv_max[0], flip_.uv_max[1], true);
}

// Called by the GE worker when the next picture is due (and it has no display list to run). Draws the picture for
// this moment, however late it is, and asks to be called again one step later; the flip's own picture closes it.
void GlBackend::tick() {
    submit();
    if (!pacing_.active) {
        redraw_only_ = true; // nothing new to show (the menu is up and no picture came): draw the last one again
        show(last_texture_, last_uv_[0], last_uv_[1]);
        redraw_only_ = false;
        have_state_ = false;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const float phase = phase_at(now);
    // A tick can run a little past its due time and still draw the same phase.
    if (live_->frame_pacing.active() && now > pacing_.next_due) {
        ++pacing_totals_[PacingEvent::TickPastDue];
        const float due_phase = phase_at(pacing_.next_due);
        if (due_phase < 0.999f && phase > due_phase) {
            ++pacing_totals_[phase >= 0.999f ? PacingEvent::IntermediateReplacedByFinal : PacingEvent::IntermediateAdvanced];
        }
    }
    if (phase >= 0.999f) {
        show_final();
        return;
    }
    show_between(phase);
    // The next one at the next slot (anchored to the flip, so waking up a little late does not add up), at once if that
    // slot has already passed, and never after the moment the flip's own picture is due.
    const auto final_due = pacing_.start + pacing_.interval - pacing_.step;
    const double slots = std::chrono::duration<double>(now - pacing_.start).count() /
                         std::chrono::duration<double>(pacing_.step).count();
    const std::chrono::steady_clock::time_point next_slot =
        pacing_.start + pacing_.step * static_cast<std::chrono::steady_clock::rep>(std::floor(slots + 0.5) + 1.0);
    pacing_.next_due = std::min(std::max(next_slot, now), final_due);
}

// The same in the middle of a display list, where one batch has ended and the next has not begun: the list is not cut,
// nor any batch, and a texture that changes is made anew (texture_for), so what the flip being shown uses is all there.
void GlBackend::tick_mid_list() {
    const auto now = std::chrono::steady_clock::now();
    if (now < pacing_.next_due) return;
    // Not once the list has begun to draw again what the picture reads as a texture: it would show half drawn.
    for (const std::uint32_t address : flip_.sampled) {
        if (const auto it = targets_.find(address); it != targets_.end() && it->second.last_draw == frame_) return;
    }
    ++mid_list_;
    tick();
    mid_list_time_ += std::chrono::steady_clock::now() - now;
}

// At a flip: how many pictures may go out in the middle of the next one's display lists. One more while the drawing thread
// had time to spare; fewer when flips come late or it has none left, and then no more for a while, longer each time.
void GlBackend::pace_mid_list() {
    using namespace std::chrono_literals;
    const auto now = std::chrono::steady_clock::now();
    const auto took = now - mid_list_flip_;
    mid_list_flip_ = now;
    // The pictures in the middle of a list go first: the rest are counted only once there are none of those.
    next_factor_ = picture_rate_.flip(took, mid_list_most_ > 0 && factor_ > 1 ? took : spare_);
    if (factor_ > 1 && took < 200ms) { // (a loading screen says nothing)
        spare_usual_ += (spare_ - spare_usual_) / 8;
        if (took > 41ms) mid_list_late_ += 8;
        else if (mid_list_late_ > 0) --mid_list_late_;
        if (mid_list_most_ > 0 && (mid_list_late_ > 16 || spare_usual_ < 500us)) {
            mid_list_late_ = 0;
            --mid_list_most_;
            mid_list_hold_ = mid_list_penalty_;
            mid_list_penalty_ = std::min(mid_list_penalty_ * 2, 150);
            mid_list_calm_ = 0;
        } else if (++mid_list_calm_ == 900) {
            mid_list_penalty_ = 30;
        } else if (mid_list_hold_ > 0) {
            --mid_list_hold_;
        } else if (mid_list_ >= mid_list_most_ && mid_list_most_ < factor_ && spare_usual_ > 3ms) {
            ++mid_list_most_;
            mid_list_hold_ = 10;
        }
    }
    mid_list_ = 0;
    spare_ = {};
}

void GlBackend::flush_pictures() {
    if (pacing_.active) {
        if (live_->frame_pacing.active() && phase_at(pacing_.next_due) < 0.999f) {
            ++pacing_totals_[PacingEvent::IntermediatePreemptedByFlip];
        }
        show_final(); // the next flip came before this one was fully shown
    }
}

// Schedules the in-between pictures, the first one due at once, ending with the flip's own picture. Returns false
// (nothing scheduled) when this flip cannot be interpolated; the caller then shows it as usual. Either way the picture
// is kept for the next flip.
// Matches the draws of this flip with the previous flip's (the second design) and, with
// MHF_INTERP_V2_LOG=1, reports once a second how the matching went: draws, matched, repaired instances, rejected
// pairs, the camera's turn and move, and the cuts.
void GlBackend::match_v2(std::uint32_t shown) {
    interpolation::mark_eligible(recording_, shown);
    v2_ready_ = false;
    v2_prepared_ = false;
    static const bool log = std::getenv("MHF_INTERP_V2_LOG") != nullptr;
    struct Totals {
        std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        unsigned flips = 0, cuts = 0, continued = 0, off_crowd = 0;
        std::uint64_t crowd_votes = 0, camera_crowd_votes = 0, crowd_voters = 0;
        std::uint64_t eligible = 0, matched = 0, repaired = 0, rejected = 0, crowded = 0, objects = 0, votes = 0, voters = 0;
        float sum_angle = 0;
        float max_angle = 0, max_distance = 0;
        double us = 0;
        std::map<std::string, unsigned> why;
    };
    thread_local Totals totals; // the drawing thread's: each runtime's pictures on their own
    if (!summaries_before_.empty()) {
        const auto t0 = std::chrono::steady_clock::now();
        const interpolation::Matching &m = matcher_.match(summaries_before_, recording_, cut_thresholds_);
        if (v2_enabled_) {
            v2_older_of_.assign(recording_.size(), -1);
            for (std::size_t i = 0; i < m.newer_of.size(); ++i) {
                if (m.newer_of[i] >= 0) v2_older_of_[static_cast<std::size_t>(m.newer_of[i])] = static_cast<std::int32_t>(i);
            }
            v2_camera_ = m.camera_found ? interpolation::rigid_motion(m.camera) : interpolation::RigidMotion{};
            v2_ready_ = m.cut == nullptr;
        }
        if (log) {
            totals.us += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            ++totals.flips;
            totals.eligible += m.eligible_newer;
            totals.matched += m.matched;
            totals.repaired += m.repaired;
            totals.rejected += m.rejected;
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
        matcher_.forget_motion();
    }
    if (v2_enabled_) {
        v2_older_ = std::move(summaries_before_);
        viewports_now_ = std::move(recording_viewports_);
        recording_viewports_.clear();
    }
    summaries_before_ = std::move(recording_);
    recording_.clear();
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
    totals = Totals{};
}

bool GlBackend::present_interpolated(RenderTarget &shown, const float uv_max[2]) {
    const auto now = std::chrono::steady_clock::now();
    const auto interval = now - last_flip_;
    last_flip_ = now;

    const GLsizei w = static_cast<GLsizei>(shown.width) * scale_, h = static_cast<GLsizei>(shown.height) * scale_;
    ensure_slot(slots_[0], w, h);
    ensure_slot(slots_[1], w, h);

    match_v2(shown.address);

    // The batches that drew to the picture being shown, and whether anything else wrote to it.
    std::vector<TapeEntry> mine;
    bool self_sampled = false;
    for (TapeEntry &e : tape_) {
        if (e.setup.target != shown.address) continue;
        self_sampled = self_sampled || e.setup.self_sampled;
        mine.push_back(std::move(e));
    }
    const bool copied = touched_.count(shown.address) != 0 || touched_.count(~0u) != 0;

    // Keep this picture for the next flip.
    gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, shown.fbo);
    gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, slots_[fill_slot_].fbo);
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    const auto ms = std::chrono::duration<double, std::milli>(interval).count();
    bool done = false;
    std::vector<int> partner;
    if (!previous_valid_) {
        ++pacing_totals_[PacingEvent::NoPrevious];
    } else if (copied || self_sampled) {
        ++pacing_totals_[PacingEvent::CopyOrSelfSample];
    } else if (ms < 22.0 || ms > 150.0) {
        ++pacing_totals_[ms < 22.0 ? PacingEvent::TooFast : PacingEvent::LongGap];
    } else if (mine.empty() || previous_.empty()) {
        ++pacing_totals_[PacingEvent::EmptyTape];
    } else if (analyze_2d(mine, previous_, partner) > kMaxChangedSprites && !clears_screen(mine)) {
        ++pacing_totals_[PacingEvent::ChangedSprites]; // lists, menus and dialogs: sprites appear, vanish or jump
    } else {
        flip_.partner = std::move(partner);
        flip_.before = std::move(previous_);
        flip_.cameras = cameras_;
        flip_.cameras_before.clear();
        for (const Camera &c : cameras_) {
            const Camera *before = continued_camera(c, previous_cameras_);
            flip_.cameras_before.push_back(before != nullptr ? *before : c);
        }
        // Where each point of this flip was in the previous one (objects that move on their own).
        std::size_t points = 0;
        for (const TapeEntry &e : flip_.before) points += e.origins.size() * 2;
        std::size_t capacity = 1024;
        while (capacity < points * 2) capacity <<= 1;
        point_table_.assign(capacity, PointSlot{});
        const std::size_t mask = capacity - 1;
        const auto slot_of = [mask](std::uint64_t key) {
            return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> 20u) & mask;
        };
        const auto insert_point = [&](std::uint64_t key, const float *position) {
            for (std::size_t i = slot_of(key);; i = (i + 1) & mask) {
                if (point_table_[i].key == 0) {
                    point_table_[i] = PointSlot{key, position};
                    return;
                }
                if (point_table_[i].key == key) return;
            }
        };
        const auto find_point = [&](std::uint64_t key) -> const float * {
            for (std::size_t i = slot_of(key);; i = (i + 1) & mask) {
                if (point_table_[i].key == key) return point_table_[i].position;
                if (point_table_[i].key == 0) return nullptr;
            }
        };
        for (const TapeEntry &e : flip_.before) {
            for (const Origin &o : e.origins) {
                if (o.x_key != 0) insert_point(o.x_key, o.x_world);
                if (o.y_key != 0 && o.y_key != o.x_key) insert_point(o.y_key, o.y_world);
            }
        }
        for (TapeEntry &e : mine) {
            for (Origin &o : e.origins) {
                if (o.x_key != 0) {
                    const float *was = find_point(o.x_key);
                    o.x_moved = was != nullptr;
                    if (o.x_moved) std::copy(was, was + 3, o.x_before);
                }
                if (o.y_key != 0) {
                    const float *was = find_point(o.y_key);
                    o.y_moved = was != nullptr;
                    if (o.y_moved) std::copy(was, was + 3, o.y_before);
                }
            }
            if (is_effect(e.setup.key)) unpair_jumping_particles(e.origins);
        }
        flip_.sampled.clear();
        for (const auto &[address, rt] : targets_) {
            const GLuint color = rt.color;
            if (color != 0 && std::ranges::any_of(mine, [color](const TapeEntry &e) { return e.setup.texture == color; })) flip_.sampled.push_back(address);
        }
        flip_.address = shown.address;
        flip_.width = shown.width;
        flip_.height = shown.height;
        flip_.stride = shown.stride;
        flip_.format = shown.format;
        flip_.before_slot = 1 - fill_slot_;
        flip_.final_texture = slots_[fill_slot_].texture;
        flip_.shadow = shadow_->pass();
        ++between_flip_; // its in-between pictures check each draw for the shadows once, the first time
        flip_.shadow.valid = shadow_->pass().valid && shadow_->done_frame() == frame_ && shadow_->pass().address == shown.address;
        flip_.uv_max[0] = uv_max[0];
        flip_.uv_max[1] = uv_max[1];
        flip_.aspect = picture_aspect_;
        pacing_.active = true;
        pacing_.start = now;
        pacing_.interval = interval;
        pacing_.step = std::chrono::duration_cast<std::chrono::steady_clock::duration>(interval / factor_);
        pacing_.next_due = now; // the first in-between picture goes out at once
        ++pacing_totals_[PacingEvent::Scheduled];
        done = true;
    }
    previous_ = std::move(mine);
    if (done) flip_.now = &previous_; // the pictures of this flip draw from it, and the next flip pairs against it
    previous_cameras_ = cameras_;
    previous_valid_ = !copied && !self_sampled && !previous_.empty();
    fill_slot_ = 1 - fill_slot_;

    static const bool log = std::getenv("MHF_INTERP_LOG") != nullptr;
    if (log && (pacing_totals_[PacingEvent::Scheduled] + pacing_totals_[PacingEvent::EmptyTape] +
                pacing_totals_[PacingEvent::CopyOrSelfSample] + pacing_totals_[PacingEvent::TooFast] +
                pacing_totals_[PacingEvent::LongGap] + pacing_totals_[PacingEvent::NoPrevious] +
                pacing_totals_[PacingEvent::ChangedSprites]) % 120 == 0) {
        std::fprintf(stderr,
                     "[interp] x%d: interpolated %llu, skipped: first %llu, copy %llu, timing %llu, shape %llu, "
                     "menus %llu; pictures on screen %.0f per second\n",
                     factor_, static_cast<unsigned long long>(pacing_totals_[PacingEvent::Scheduled]),
                     static_cast<unsigned long long>(pacing_totals_[PacingEvent::NoPrevious]),
                     static_cast<unsigned long long>(pacing_totals_[PacingEvent::CopyOrSelfSample]),
                     static_cast<unsigned long long>(pacing_totals_[PacingEvent::TooFast] + pacing_totals_[PacingEvent::LongGap]),
                     static_cast<unsigned long long>(pacing_totals_[PacingEvent::EmptyTape]),
                     static_cast<unsigned long long>(pacing_totals_[PacingEvent::ChangedSprites]),
                     log_time_ == std::chrono::steady_clock::time_point{}
                         ? 0.0
                         : static_cast<double>(shown_ - log_shown_) /
                               std::chrono::duration<double>(now - log_time_).count());
        log_shown_ = shown_;
        log_time_ = now;
        if (cost_.shows > 0) {
            const double s = static_cast<double>(cost_.shows);
            std::fprintf(stderr, "[interp] each picture put on the window: %.2f ms in total, %.2f ms of it in the buffer swap\n",
                         cost_.show_us / s / 1000.0, cost_.swap_us / s / 1000.0);
        }
        if (cost_.pictures > 0) {
            const double n = static_cast<double>(cost_.pictures);
            std::fprintf(stderr,
                         "[interp] per in-between picture: calc %.2f ms, upload %.2f ms, state %.2f ms, draw calls %.2f ms "
                         "(%.0f batches, %.0f vertices)\n",
                         cost_.calc_us / n / 1000.0, cost_.upload_us / n / 1000.0, cost_.state_us / n / 1000.0,
                         cost_.draw_us / n / 1000.0, static_cast<double>(cost_.batches) / n,
                         static_cast<double>(cost_.vertices) / n);
            cost_ = {};
        }
    }
    return done;
}

// Draws `source` small and blurs it a few times, wider each time, into blur_texture_[0].
void GlBackend::build_blur(GLuint source, float uv_max_x, float uv_max_y) {
    if (blur_fbo_[0] == 0) {
        gl_.GenTextures(2, blur_texture_);
        gl_.GenFramebuffers(2, blur_fbo_);
        for (int i = 0; i < 2; ++i) {
            gl_.BindTexture(GL_TEXTURE_2D, blur_texture_[i]);
            gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kBlurW, kBlurH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            set_texture_params(true, true, true);
            gl_.BindFramebuffer(GL_FRAMEBUFFER, blur_fbo_[i]);
            gl_.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, blur_texture_[i], 0);
        }
    }
    gl_.Disable(GL_SCISSOR_TEST);
    gl_.Disable(GL_DEPTH_TEST);
    gl_.Disable(GL_BLEND);
    gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    gl_.Viewport(0, 0, kBlurW, kBlurH);
    gl_.BindVertexArray(empty_vao_);
    gl_.ActiveTexture(GL_TEXTURE0);

    // The picture itself, shrunk: with the present shader (which flips), so row 0 of the target is the picture's bottom.
    gl_.BindFramebuffer(GL_FRAMEBUFFER, blur_fbo_[0]);
    gl_.UseProgram(present_program_);
    gl_.Uniform1i(present_tex_, 0);
    gl_.Uniform2f(present_uv_max_, uv_max_x, uv_max_y);
    gl_.BindTexture(GL_TEXTURE_2D, source);
    set_texture_params(true, true, true);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    // Blur: horizontal then vertical, three times, each wider than the last. These passes do not flip.
    gl_.UseProgram(blur_program_);
    gl_.Uniform1i(blur_tex_, 0);
    gl_.Uniform2f(blur_uv_off_, 0.0f, 0.0f);
    gl_.Uniform2f(blur_uv_scale_, 1.0f, 1.0f);
    gl_.Uniform1f(blur_dim_, 1.0f);
    const float widths[3] = {1.0f, 2.0f, 4.0f};
    for (const float width : widths) {
        const float steps[2][2] = {{width / kBlurW, 0.0f}, {0.0f, width / kBlurH}};
        for (const auto &step : steps) {
            gl_.BindFramebuffer(GL_FRAMEBUFFER, blur_fbo_[1]);
            gl_.BindTexture(GL_TEXTURE_2D, blur_texture_[0]);
            gl_.Uniform2f(blur_dir_, step[0], step[1]);
            gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            std::swap(blur_texture_[0], blur_texture_[1]); // the result is blur_texture_[0] again
            std::swap(blur_fbo_[0], blur_fbo_[1]);
        }
    }
    blur_source_ = source;
    blur_ready_ = true;
    have_state_ = false;
}

// Fills the window with the blurred picture, cropped (not stretched) to the window's shape, and darkened.
void GlBackend::draw_blurred_background(int window_w, int window_h) {
    gl_.BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl_.Viewport(0, 0, window_w, window_h);
    gl_.Disable(GL_BLEND);
    gl_.Disable(GL_DEPTH_TEST);
    gl_.UseProgram(blur_program_);
    gl_.Uniform1i(blur_tex_, 0);
    const float picture = 480.0f / 272.0f, window = static_cast<float>(window_w) / static_cast<float>(window_h);
    float off_x = 0.0f, off_y = 0.0f, scale_x = 1.0f, scale_y = 1.0f;
    if (window > picture) { // wider than the picture: crop its top and bottom
        scale_y = picture / window;
        off_y = (1.0f - scale_y) * 0.5f;
    } else {                // taller: crop its sides
        scale_x = window / picture;
        off_x = (1.0f - scale_x) * 0.5f;
    }
    gl_.Uniform2f(blur_uv_off_, off_x, off_y);
    gl_.Uniform2f(blur_uv_scale_, scale_x, scale_y);
    gl_.Uniform2f(blur_dir_, 0.0f, 0.0f);
    gl_.Uniform1f(blur_dim_, 0.55f);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, blur_texture_[0]);
    set_texture_params(true, true, true);
    gl_.BindVertexArray(empty_vao_);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

// The player changed the internal resolution: every render target is drawn again at the new size (what was on it is
// scaled, so the picture does not flash), and what was made for the old size is dropped.
void GlBackend::apply_live_scale() {
    const int wanted = std::clamp(live_->scale.exchange(0), 0, 10);
    if (wanted == 0 || wanted == scale_) return;
    have_state_ = false;
    const int old_scale = scale_;
    for (auto &entry : targets_) {
        RenderTarget &rt = entry.second;
        const GLuint old_fbo = rt.fbo, old_color = rt.color, old_depth = rt.depth;
        const GLsizei old_w = static_cast<GLsizei>(rt.width) * old_scale, old_h = static_cast<GLsizei>(rt.height) * old_scale;
        rt.fbo = 0; // allocate() must not copy from the old one at the old size
        scale_ = wanted;
        allocate(rt, rt.height);
        scale_ = old_scale;
        const GLsizei new_w = static_cast<GLsizei>(rt.width) * wanted, new_h = static_cast<GLsizei>(rt.height) * wanted;
        gl_.BindFramebuffer(GL_READ_FRAMEBUFFER, old_fbo);
        gl_.BindFramebuffer(GL_DRAW_FRAMEBUFFER, rt.fbo);
        gl_.Disable(GL_SCISSOR_TEST);
        gl_.ColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        gl_.BlitFramebuffer(0, 0, old_w, old_h, 0, 0, new_w, new_h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        gl_.DeleteFramebuffers(1, &old_fbo);
        gl_.DeleteTextures(1, &old_color);
        gl_.DeleteTextures(1, &old_depth);
    }
    scale_ = wanted;
    for (Slot &slot : slots_) {
        if (slot.fbo != 0) {
            gl_.DeleteFramebuffers(1, &slot.fbo);
            gl_.DeleteTextures(1, &slot.texture);
        }
        slot = Slot{};
    }
    if (scratch_.fbo != 0) {
        gl_.DeleteFramebuffers(1, &scratch_.fbo);
        gl_.DeleteTextures(1, &scratch_.color);
        gl_.DeleteTextures(1, &scratch_.depth);
    }
    scratch_ = RenderTarget{};
    previous_valid_ = false;
    last_texture_ = 0;
    blur_ready_ = false;
    drop_smaa_targets();
    std::fprintf(stderr, "[gl] internal resolution now %dx%d\n", 480 * scale_, 272 * scale_);
}

// The player changed the frame rate: from the next picture on, the game's flips are followed by the new number of
// in-between pictures (or by none).
void GlBackend::apply_live_fps() {
    const int fps = live_->fps.exchange(0);
    if (fps <= 0) return;
    const int factor = std::clamp((fps + 15) / 30, 1, 6);
    picture_rate_.want(factor);
    next_factor_ = 0;
    if (factor == factor_) return;
    set_factor(factor);
    std::fprintf(stderr, "[gl] frame rate now %d fps\n", factor_ * 30);
}

void GlBackend::set_factor(int factor) {
    if (pacing_.active) show_final(); // its pictures in between draw from what is let go here
    factor_ = factor;
    if (interpolate_ == (factor > 1)) return; // the next flip still pairs with this one
    interpolate_ = factor > 1;
    // The in-between pictures of the flip being shown that are still to come draw from previous_: they are left out, its own
    // picture shows now.
    if (pacing_.active) show_final();
    flip_.now = nullptr;
    previous_valid_ = false;
    previous_.clear();
}

void GlBackend::draw_overlay() {
    if (overlay_ == nullptr) return;
    {
        std::lock_guard lock(overlay_->mutex);
        if (overlay_->generation != overlay_generation_) {
            overlay_generation_ = overlay_->generation;
            if (overlay_->visible && !overlay_visible_) overlay_shown_at_ = SDL_GetTicks();
            overlay_visible_ = overlay_->visible && overlay_->width > 0;
            if (overlay_visible_) {
                gl_.BindTexture(GL_TEXTURE_2D, overlay_texture_);
                gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
                gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, overlay_->width, overlay_->height, 0, GL_RGBA,
                               GL_UNSIGNED_BYTE, overlay_->pixels.data());
            }
        }
    }
    if (!overlay_visible_) return;
    const float t = static_cast<float>(SDL_GetTicks() - overlay_shown_at_) / 150.0f;
    const float alpha = std::clamp(t, 0.0f, 1.0f);
    draw_over(overlay_texture_, alpha * (2.0f - alpha)); // ease out
}

// The fps counter, white with a black outline as the game's own text, in the window's top right corner: in the black
// bars when there are some, at the same place whatever the game shows.
void GlBackend::draw_fps(int window_w, int window_h) {
    // Of the PSP's 480 x 272: above the figures the game has in that corner (the zenny in its shops), from y 9 down.
    constexpr int kWidth = 44, kHeight = 10;
    constexpr float kSize = 7.5f, kMargin = 4.0f, kTop = 1.5f, kOutline = 0.6f;
    const int value = fps_.value();
    const float scale = std::min(static_cast<float>(window_w) / 480.0f, static_cast<float>(window_h) / 272.0f);
    if (value < 0 || scale <= 0.0f) return;
    if (value != fps_drawn_ || scale != fps_scale_) {
        if (!fps_painter_) fps_painter_ = std::make_unique<overlay::Painter>(live_->font_folder);
        fps_drawn_ = value;
        fps_scale_ = scale;
        fps_w_ = static_cast<int>(std::ceil(kWidth * scale));
        fps_h_ = static_cast<int>(std::ceil(kHeight * scale));
        overlay::Painter &p = *fps_painter_;
        const std::string text = std::to_string(value) + " FPS";
        p.begin(fps_pixels_, fps_w_, fps_h_, scale);
        const float x = kWidth - kMargin - p.measure(text, kSize, true), y = kTop + kSize * 0.75f;
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
                if (dx != 0 || dy != 0)
                    p.text(x + static_cast<float>(dx) * kOutline, y + static_cast<float>(dy) * kOutline, text, kSize, overlay::kBlack, 0.8f, true);
        p.text(x, y, text, kSize, overlay::kWhite, 1.0f, true);
        p.end();
        gl_.ActiveTexture(GL_TEXTURE0);
        gl_.BindTexture(GL_TEXTURE_2D, fps_texture_);
        gl_.PixelStorei(GL_UNPACK_ALIGNMENT, 4);
        gl_.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, fps_w_, fps_h_, 0, GL_RGBA, GL_UNSIGNED_BYTE, fps_pixels_.data());
    }
    gl_.Viewport(window_w - fps_w_, window_h - fps_h_, fps_w_, fps_h_);
    draw_over(fps_texture_, 1.0f);
}

// Blends a picture (premultiplied) over the window, filling the viewport.
void GlBackend::draw_over(GLuint texture, float alpha) {
    gl_.Disable(GL_DEPTH_TEST);
    gl_.Enable(GL_BLEND);
    gl_.BlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    gl_.BlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl_.UseProgram(overlay_program_);
    gl_.Uniform1i(overlay_tex_, 0);
    gl_.Uniform1f(overlay_alpha_, alpha);
    gl_.Uniform2f(overlay_uv_max_, 1.0f, 1.0f);
    gl_.ActiveTexture(GL_TEXTURE0);
    gl_.BindTexture(GL_TEXTURE_2D, texture);
    set_texture_params(true, true, true);
    gl_.BindVertexArray(empty_vao_);
    gl_.DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl_.Disable(GL_BLEND);
}

void GlBackend::dump_window(int w, int h) {
    static const char *folder = std::getenv("MHF_GL_DUMP");
    static const unsigned long every = [] {
        const char *v = std::getenv("MHF_GL_DUMP_EVERY");
        return v != nullptr ? std::max(1ul, std::strtoul(v, nullptr, 10)) : 60ul;
    }();
    static const unsigned long from = [] {
        const char *v = std::getenv("MHF_GL_DUMP_FROM"); // first presented frame to dump
        return v != nullptr ? std::strtoul(v, nullptr, 10) : 0ul;
    }();
    if (folder == nullptr || w <= 0 || h <= 0 || shown_ < from || shown_ % every != 0) return;
    if (std::error_code ec; !std::filesystem::is_directory(folder, ec)) return; // made and removed to say when
    gl_.PixelStorei(GL_PACK_ALIGNMENT, 1);
#if defined(MHF_GLES)
    // Read as RGBA, the one format OpenGL ES must give back, and written without the alpha.
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * h * 4u);
    gl_.ReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgb.data());
    for (std::size_t i = 0, n = static_cast<std::size_t>(w) * h; i < n; ++i) {
        rgb[i * 3u] = rgb[i * 4u];
        rgb[i * 3u + 1u] = rgb[i * 4u + 1u];
        rgb[i * 3u + 2u] = rgb[i * 4u + 2u];
    }
#else
    // As RGB directly: the interpolation test dumps every picture, and a conversion here slows it under sanitizers.
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * h * 3u);
    gl_.ReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
#endif
    char path[1024];
    std::snprintf(path, sizeof path, "%s/gl_%06llu.ppm", folder, static_cast<unsigned long long>(shown_));
    if (std::FILE *f = std::fopen(path, "wb")) {
        std::fprintf(f, "P6\n%d %d\n255\n", w, h);
        for (int y = h - 1; y >= 0; --y) std::fwrite(rgb.data() + static_cast<std::size_t>(y) * w * 3u, 1, static_cast<std::size_t>(w) * 3u, f);
        std::fclose(f);
    }
}

} // namespace

std::unique_ptr<gpu::Backend> make_gl_backend(SDL_Window *window, int scale, psprecomp::GuestMemory &memory,
                                              TextureFilter texture_filter, OverlayImage *overlay, int target_fps,
                                              LiveSettings *live) {
    if (const char *v = std::getenv("MHF_FPS")) target_fps = std::atoi(v); // testing aid
    // The game flips at 30 fps: the output rate is a whole multiple of it, from 1x (as the game) to 6x (180 fps).
    const int factor = std::clamp((target_fps + 15) / 30, 1, 6);
    auto backend = std::make_unique<GlBackend>(window, scale, memory, texture_filter, overlay, factor, live);
    if (!backend->init()) return nullptr;
    return backend;
}

} // namespace mhf::psp
