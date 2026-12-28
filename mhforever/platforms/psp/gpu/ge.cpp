#include "ge.hpp"

#include <algorithm>
#include <vector>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>

namespace mhf::psp::gpu {

namespace {

enum : std::uint32_t {
    kNop = 0x00, kVaddr = 0x01, kIaddr = 0x02, kPrim = 0x04, kBezier = 0x05, kSpline = 0x06, kBoundingBox = 0x07,
    kJump = 0x08, kBJump = 0x09, kCall = 0x0A, kRet = 0x0B, kEnd = 0x0C, kSignal = 0x0E, kFinish = 0x0F,
    kBase = 0x10, kVertexType = 0x12, kOffsetAddr = 0x13, kOrigin = 0x14,
    kLightingEnable = 0x17, kLightEnable0 = 0x18, kCullFaceEnable = 0x1D, kTextureMapEnable = 0x1E,
    kFogEnable = 0x1F, kAlphaBlendEnable = 0x21, kAlphaTestEnable = 0x22, kZTestEnable = 0x23,
    kStencilTestEnable = 0x24, kColorTestEnable = 0x27, kLogicOpEnable = 0x28,
    kBoneMatrixNumber = 0x2A, kBoneMatrixData = 0x2B, kMorphWeight0 = 0x2C,
    kWorldMatrixNumber = 0x3A, kWorldMatrixData = 0x3B, kViewMatrixNumber = 0x3C, kViewMatrixData = 0x3D,
    kProjMatrixNumber = 0x3E, kProjMatrixData = 0x3F, kTgenMatrixNumber = 0x40, kTgenMatrixData = 0x41,
    kViewportXScale = 0x42, kViewportYScale = 0x43, kViewportZScale = 0x44,
    kViewportXCenter = 0x45, kViewportYCenter = 0x46, kViewportZCenter = 0x47,
    kTexScaleU = 0x48, kTexScaleV = 0x49, kTexOffsetU = 0x4A, kTexOffsetV = 0x4B, kOffsetX = 0x4C, kOffsetY = 0x4D,
    kShadeMode = 0x50, kReverseNormal = 0x51, kMaterialUpdate = 0x53, kMaterialEmissive = 0x54,
    kMaterialAmbient = 0x55, kMaterialDiffuse = 0x56, kMaterialSpecular = 0x57, kMaterialAlpha = 0x58,
    kMaterialSpecularCoef = 0x5B, kAmbientColor = 0x5C, kAmbientAlpha = 0x5D, kLightMode = 0x5E,
    kLightType0 = 0x5F, kLightPos0 = 0x63, kLightDir0 = 0x6F, kLightAtt0 = 0x7B, kLightSpotExp0 = 0x87,
    kLightSpotCutoff0 = 0x8B, kLightColor0 = 0x8F,
    kCull = 0x9B, kFramebufPtr = 0x9C, kFramebufWidth = 0x9D, kZbufPtr = 0x9E, kZbufWidth = 0x9F,
    kTexAddr0 = 0xA0, kTexBufWidth0 = 0xA8, kClutAddr = 0xB0, kClutAddrUpper = 0xB1,
    kTransferSrc = 0xB2, kTransferSrcW = 0xB3, kTransferDst = 0xB4, kTransferDstW = 0xB5, kTexSize0 = 0xB8,
    kTexMapMode = 0xC0, kTexShadeLs = 0xC1, kTexMode = 0xC2, kTexFormat = 0xC3, kLoadClut = 0xC4,
    kClutFormat = 0xC5, kTexFilter = 0xC6, kTexWrap = 0xC7, kTexFunc = 0xC9, kTexEnvColor = 0xCA,
    kFog1 = 0xCD, kFog2 = 0xCE, kFogColor = 0xCF, kFramebufPixFormat = 0xD2, kClearMode = 0xD3,
    kScissor1 = 0xD4, kScissor2 = 0xD5, kMinZ = 0xD6, kMaxZ = 0xD7, kColorTest = 0xD8, kColorRef = 0xD9,
    kColorTestMask = 0xDA, kAlphaTest = 0xDB, kStencilTest = 0xDC, kStencilOp = 0xDD, kZTest = 0xDE,
    kBlendMode = 0xDF, kBlendFixedA = 0xE0, kBlendFixedB = 0xE1, kLogicOp = 0xE6, kZWriteDisable = 0xE7,
    kMaskRgb = 0xE8, kMaskAlpha = 0xE9, kTransferStart = 0xEA, kTransferSrcPos = 0xEB, kTransferDstPos = 0xEC,
    kTransferSize = 0xEE,
};

constexpr std::uint32_t kVram = 0x04000000u;

std::uint32_t pack(float r, float g, float b, float a) {
    auto c = [](float v) { return static_cast<std::uint32_t>((v > 0.0f ? std::min(v, 255.0f) : 0.0f) + 0.5f) & 0xFFu; }; // not a number: 0
    return c(r) | (c(g) << 8u) | (c(b) << 16u) | (c(a) << 24u);
}

void unpack(std::uint32_t abgr, float out[4]) {
    out[0] = static_cast<float>(abgr & 0xFFu);
    out[1] = static_cast<float>((abgr >> 8u) & 0xFFu);
    out[2] = static_cast<float>((abgr >> 16u) & 0xFFu);
    out[3] = static_cast<float>(abgr >> 24u);
}

std::uint32_t expand5(std::uint32_t v) { return (v << 3u) | (v >> 2u); }
std::uint32_t expand6(std::uint32_t v) { return (v << 2u) | (v >> 4u); }
std::uint32_t expand4(std::uint32_t v) { return v | (v << 4u); }

// 16-bit color in one of the PSP formats → ABGR8888.
std::uint32_t decode16(std::uint32_t p, std::uint32_t format) {
    switch (format) {
    case 0: return expand5(p & 31u) | (expand6((p >> 5u) & 63u) << 8u) | (expand5((p >> 11u) & 31u) << 16u) | 0xFF000000u;
    case 1: return expand5(p & 31u) | (expand5((p >> 5u) & 31u) << 8u) | (expand5((p >> 10u) & 31u) << 16u) |
                   ((p & 0x8000u) != 0 ? 0xFF000000u : 0u);
    default: return expand4(p & 15u) | (expand4((p >> 4u) & 15u) << 8u) | (expand4((p >> 8u) & 15u) << 16u) |
                    (expand4((p >> 12u) & 15u) << 24u);
    }
}

std::uint32_t encode16(std::uint32_t c, std::uint32_t format) {
    const std::uint32_t r = c & 0xFFu, g = (c >> 8u) & 0xFFu, b = (c >> 16u) & 0xFFu, a = c >> 24u;
    switch (format) {
    case 0: return (r >> 3u) | ((g >> 2u) << 5u) | ((b >> 3u) << 11u);
    case 1: return (r >> 3u) | ((g >> 3u) << 5u) | ((b >> 3u) << 10u) | ((a >= 0x80u) ? 0x8000u : 0u);
    default: return (r >> 4u) | ((g >> 4u) << 4u) | ((b >> 4u) << 8u) | ((a >> 4u) << 12u);
    }
}

void mul43(const Matrix43 &m, const float in[3], float out[3], float w = 1.0f) {
    for (int i = 0; i < 3; ++i) {
        out[i] = in[0] * m.m[static_cast<std::size_t>(i)] + in[1] * m.m[static_cast<std::size_t>(3 + i)] +
                 in[2] * m.m[static_cast<std::size_t>(6 + i)] + w * m.m[static_cast<std::size_t>(9 + i)];
    }
}

void mul44(const Matrix44 &m, const float in[4], float out[4]) {
    for (int i = 0; i < 4; ++i) {
        out[i] = in[0] * m.m[static_cast<std::size_t>(i)] + in[1] * m.m[static_cast<std::size_t>(4 + i)] +
                 in[2] * m.m[static_cast<std::size_t>(8 + i)] + in[3] * m.m[static_cast<std::size_t>(12 + i)];
    }
}

bool compare(std::uint32_t func, int value, int ref) {
    switch (func & 7u) {
    case 0: return false;
    case 1: return true;
    case 2: return value == ref;
    case 3: return value != ref;
    case 4: return value < ref;
    case 5: return value <= ref;
    case 6: return value > ref;
    default: return value >= ref;
    }
}

Vertex lerp(const Vertex &a, const Vertex &b, float t) {
    auto l = [t](float x, float y) { return x + (y - x) * t; };
    Vertex v;
    v.x = l(a.x, b.x); v.y = l(a.y, b.y); v.z = l(a.z, b.z); v.w = l(a.w, b.w);
    v.u = l(a.u, b.u); v.v = l(a.v, b.v);
    v.r = l(a.r, b.r); v.g = l(a.g, b.g); v.b = l(a.b, b.b); v.a = l(a.a, b.a);
    v.sr = l(a.sr, b.sr); v.sg = l(a.sg, b.sg); v.sb = l(a.sb, b.sb);
    v.fog = l(a.fog, b.fog);
    for (int i = 0; i < 3; ++i) v.world[i] = l(a.world[i], b.world[i]);
    v.has_world = a.has_world && b.has_world;
    return v;
}

} // namespace

float float24(std::uint32_t data) { return std::bit_cast<float>(data << 8u); }

Ge::Ge(psprecomp::GuestMemory &memory) {
    ram_size_ = memory.size();
    ram_ = memory.raw_pointer(psprecomp::GuestMemory::kPhysicalBase, ram_size_);
    vram_ = memory.raw_pointer(psprecomp::GuestMemory::kVramPhysicalBase, psprecomp::GuestMemory::kVramSize);
}

// ---------------------------------------------------------------- display lists

Ge::ListResult Ge::run(std::uint32_t pc, std::uint32_t stall, const ListEvent &on_event) {
    // A list that starts with a table of layers (how Monster Hunter sorts its 2D, DrawInfo::layer): entries of two
    // words, a BASE and the JUMP to what the layer holds, which jumps back to the next entry. The game keeps two such
    // lists, one per flip, and what a layer holds may lie right after the table, so the table is measured: it lasts as
    // long as the words are a BASE and a JUMP.
    layers_start_ = pc;
    layers_end_ = pc;
    while (layers_end_ - pc < kMaxLayers * 8u && (rd32(layers_end_) >> 24u) == kBase && (rd32(layers_end_ + 4u) >> 24u) == kJump) {
        layers_end_ += 8u;
    }
    layer_ = DrawInfo::kNoLayer;
    const ListResult result = run_commands(pc, stall, on_event);
    changing();
    if (backend_ != nullptr) backend_->flush();
    if (LeftOut::on()) left_out_.picture_done();
    return result;
}

Ge::ListResult Ge::run_commands(std::uint32_t pc, std::uint32_t stall, const ListEvent &on_event) {
    constexpr std::uint64_t kMaxCommands = 20'000'000u;
    for (std::uint64_t n = 0; n < kMaxCommands; ++n) {
        if (stall != 0 && (pc & 0x0FFFFFFFu) == (stall & 0x0FFFFFFFu)) {
            return {pc, false, true};
        }
        const std::uint32_t word = rd32(pc);
        const std::uint32_t cmd = word >> 24u;
        const std::uint32_t data = word & 0x00FFFFFFu;
        const std::uint32_t here = pc;
        pc += 4u;
        ++stats_.commands;
        auto relative = [&](std::uint32_t d) { return (offset_ + (((base_ & 0x000F0000u) << 8u) | d)) & 0x0FFFFFFFu; };
        switch (cmd) {
        case kJump:
            // The JUMP of an entry of the list's table of layers: what follows is in that layer.
            if (here >= layers_start_ && here < layers_end_ && ((here - layers_start_) & 7u) == 4u) {
                changing();
                layer_ = (here - layers_start_) / 8u;
            }
            pc = relative(data & 0x00FFFFFCu);
            continue;
        case kBJump: continue; // taken only when the last bounding box was invisible; we draw everything
        case kCall:
            call_stack_.push_back(pc);
            call_stack_.push_back(offset_);
            pc = relative(data & 0x00FFFFFCu);
            continue;
        case kRet:
            if (call_stack_.size() >= 2) {
                offset_ = call_stack_.back();
                call_stack_.pop_back();
                pc = call_stack_.back();
                call_stack_.pop_back();
            }
            continue;
        case kSignal: {
            const std::uint32_t next = rd32(pc);
            if ((next >> 24u) == kEnd) pc += 4u; // SIGNAL is paired with the END that follows it
            changing();
            if (on_event) on_event(false, data & 0xFFFFu);
            continue;
        }
        case kFinish:
            changing();
            if (on_event) on_event(true, data & 0xFFFFu);
            continue;
        case kEnd:
            call_stack_.clear();
            return {pc, true, false};
        case kBase: base_ = data; regs_[cmd] = data; continue;
        case kOffsetAddr: offset_ = data << 8u; continue;
        case kOrigin: offset_ = here & 0x0FFFFFFFu; continue;
        case kVaddr: regs_[cmd] = relative(data); continue;
        case kIaddr: regs_[cmd] = relative(data); continue;
        default: execute(word, here); continue;
        }
    }
    std::fprintf(stderr, "[ge] display list did not end within the command limit at %08X\n", pc);
    return {pc, true, false};
}

// One number of a matrix: the gathered commands are drawn first when it changes (bit for bit).
void Ge::write_matrix(float &place, std::uint32_t data) {
    const float value = float24(data);
    if (std::bit_cast<std::uint32_t>(place) == std::bit_cast<std::uint32_t>(value)) return;
    changing();
    place = value;
}

void Ge::execute(std::uint32_t word, std::uint32_t) {
    const std::uint32_t cmd = word >> 24u;
    const std::uint32_t data = word & 0x00FFFFFFu;
    switch (cmd) {
    case kPrim: regs_[cmd] = data; draw_primitive(data); return;
    case kBezier: case kSpline: draw_bezier_or_spline(cmd, data); return;
    case kBoundingBox: return;
    case kWorldMatrixNumber: world_i_ = data & 15u; return;
    case kWorldMatrixData: if (world_i_ < 12) write_matrix(world_.m[world_i_++], data); return;
    case kViewMatrixNumber: view_i_ = data & 15u; return;
    case kViewMatrixData: if (view_i_ < 12) write_matrix(view_.m[view_i_++], data); ++camera_generation_; return;
    case kProjMatrixNumber: proj_i_ = data & 15u; return;
    case kProjMatrixData: if (proj_i_ < 16) write_matrix(proj_.m[proj_i_++], data); ++camera_generation_; return;
    case kTgenMatrixNumber: texgen_i_ = data & 15u; return;
    case kTgenMatrixData: if (texgen_i_ < 12) write_matrix(texgen_.m[texgen_i_++], data); return;
    case kBoneMatrixNumber: bone_i_ = data & 0x7Fu; return;
    case kBoneMatrixData:
        if (bone_i_ < 96) {
            write_matrix(bones_[bone_i_ / 12].m[bone_i_ % 12], data);
            ++bone_i_;
        }
        return;
    case kLoadClut: changing(); load_clut(data); return;
    case kTransferStart: changing(); block_transfer(data); return;
    default:
        if (cmd >= kMorphWeight0 && cmd < kMorphWeight0 + 8) write_matrix(morph_[cmd - kMorphWeight0], data);
        if (regs_[cmd] == data) return; // written again with what it holds: nothing changes
        changing();
        if ((cmd >= kViewportXScale && cmd <= kViewportZCenter) || cmd == kOffsetX || cmd == kOffsetY) ++camera_generation_;
        regs_[cmd] = data;
        return;
    }
}

// ---------------------------------------------------------------- vertex decoding

namespace {
using Layout = VertexLayout;
unsigned type_size(unsigned format, unsigned base) { return format == 0 ? 0 : (format == 3 ? 4u : format) * base; }
unsigned align_of(unsigned format) { return format == 3 ? 4u : format; }

Layout layout_for(std::uint32_t vt) {
    const unsigned tc = vt & 3u, color = (vt >> 2u) & 7u, normal = (vt >> 5u) & 3u, pos = (vt >> 7u) & 3u;
    const unsigned weight = (vt >> 9u) & 3u, weights = ((vt >> 14u) & 7u) + 1u;
    Layout l;
    unsigned offset = 0, biggest = 1;
    auto place = [&](unsigned bytes, unsigned alignment) {
        offset = (offset + alignment - 1u) & ~(alignment - 1u);
        const unsigned at = offset;
        offset += bytes;
        biggest = std::max(biggest, alignment);
        return at;
    };
    if (weight != 0) l.weight_offset = place(type_size(weight, 1) * weights, align_of(weight));
    if (tc != 0) l.tc_offset = place(type_size(tc, 1) * 2u, align_of(tc));
    if (color != 0) {
        const unsigned bytes = color == 7 ? 4u : 2u;
        l.color_offset = place(bytes, bytes);
    }
    if (normal != 0) l.normal_offset = place(type_size(normal, 1) * 3u, align_of(normal));
    l.pos_offset = place(type_size(pos != 0 ? pos : 3u, 1) * 3u, align_of(pos != 0 ? pos : 3u));
    l.size = (offset + biggest - 1u) & ~(biggest - 1u);
    return l;
}
} // namespace

std::uint32_t Ge::vertex_size() const {
    const std::uint32_t vt = regs_[kVertexType];
    const unsigned morphs = ((vt >> 18u) & 7u) + 1u;
    return layout_for(vt).size * morphs;
}

// Reads a vertex's parts at an offset from its start: from guest memory (an address outside it reads 0, like the
// reference path), or from host memory known to hold all of the vertex.
struct GuestRead {
    const Ge &ge;
    std::uint32_t address;
    std::uint8_t u8(std::uint32_t o) const { return ge.rd8(address + o); }
    std::uint16_t u16(std::uint32_t o) const { return ge.rd16(address + o); }
    std::uint32_t u32(std::uint32_t o) const { return ge.rd32(address + o); }
};
struct HostRead {
    const std::uint8_t *p;
    std::uint8_t u8(std::uint32_t o) const { return p[o]; }
    std::uint16_t u16(std::uint32_t o) const {
        std::uint16_t v;
        std::memcpy(&v, p + o, 2);
        return v;
    }
    std::uint32_t u32(std::uint32_t o) const {
        std::uint32_t v;
        std::memcpy(&v, p + o, 4);
        return v;
    }
};

Ge::DecodedVertex Ge::decode_vertex(std::uint32_t address) const {
    const std::uint32_t vt = regs_[kVertexType];
    return decode_with(GuestRead{*this, address}, vt, layout_for(vt));
}

template <typename Read> Ge::DecodedVertex Ge::decode_with(const Read &read, std::uint32_t vt, const VertexLayout &l) const {
    const bool through = (vt & (1u << 23u)) != 0;
    const unsigned tc = vt & 3u, color = (vt >> 2u) & 7u, normal = (vt >> 5u) & 3u, pos = (vt >> 7u) & 3u;
    const unsigned weight = (vt >> 9u) & 3u, weights = ((vt >> 14u) & 7u) + 1u;
    const unsigned morphs = ((vt >> 18u) & 7u) + 1u;
    auto s8 = [&](std::uint32_t a) { return static_cast<float>(static_cast<std::int8_t>(read.u8(a))); };
    auto u8 = [&](std::uint32_t a) { return static_cast<float>(read.u8(a)); };
    auto s16 = [&](std::uint32_t a) { return static_cast<float>(static_cast<std::int16_t>(read.u16(a))); };
    auto u16 = [&](std::uint32_t a) { return static_cast<float>(read.u16(a)); };
    auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(read.u32(a)); };

    DecodedVertex out{};
    for (unsigned m = 0; m < morphs; ++m) {
        const std::uint32_t v = m * l.size;
        const float mw = morphs > 1 ? morph_[m] : 1.0f;
        if (weight != 0) {
            for (unsigned i = 0; i < weights && i < 8; ++i) {
                const std::uint32_t a = v + l.weight_offset + i * type_size(weight, 1);
                out.weights[i] += mw * (weight == 1 ? u8(a) / 128.0f : weight == 2 ? u16(a) / 32768.0f : f32(a));
            }
        }
        if (tc != 0) {
            for (unsigned i = 0; i < 2; ++i) {
                const std::uint32_t a = v + l.tc_offset + i * type_size(tc, 1);
                float t = tc == 1 ? u8(a) : tc == 2 ? u16(a) : f32(a);
                if (!through) t = tc == 1 ? t / 128.0f : tc == 2 ? t / 32768.0f : t;
                out.uv[i] += mw * t;
            }
        }
        if (color != 0) {
            float c[4];
            const std::uint32_t a = v + l.color_offset;
            if (color == 7) unpack(read.u32(a), c);
            else unpack(decode16(read.u16(a), color - 4u), c);
            for (int i = 0; i < 4; ++i) out.color[i] = (m == 0 ? 0.0f : out.color[i]) + mw * c[i];
            out.has_color = true;
        }
        if (normal != 0) {
            for (unsigned i = 0; i < 3; ++i) {
                const std::uint32_t a = v + l.normal_offset + i * type_size(normal, 1);
                out.normal[i] += mw * (normal == 1 ? s8(a) / 128.0f : normal == 2 ? s16(a) / 32768.0f : f32(a));
            }
            out.has_normal = true;
        }
        const unsigned pf = pos != 0 ? pos : 3u;
        for (unsigned i = 0; i < 3; ++i) {
            const std::uint32_t a = v + l.pos_offset + i * type_size(pf, 1);
            float p;
            if (through) {
                p = pf == 1 ? s8(a) : pf == 2 ? (i == 2 ? u16(a) : s16(a)) : f32(a);
            } else {
                p = pf == 1 ? s8(a) / 128.0f : pf == 2 ? s16(a) / 32768.0f : f32(a);
            }
            out.pos[i] += mw * p;
        }
    }
    return out;
}

namespace {
// Bit for bit (MHF_GE_CHECK).
bool same_vertex(const Vertex &a, const Vertex &b) {
    const float fa[] = {a.x, a.y, a.z, a.w, a.u, a.v, a.r, a.g, a.b, a.a, a.sr, a.sg, a.sb, a.fog, a.world[0], a.world[1], a.world[2]};
    const float fb[] = {b.x, b.y, b.z, b.w, b.u, b.v, b.r, b.g, b.b, b.a, b.sr, b.sg, b.sb, b.fog, b.world[0], b.world[1], b.world[2]};
    for (std::size_t i = 0; i < std::size(fa); ++i) {
        if (std::bit_cast<std::uint32_t>(fa[i]) != std::bit_cast<std::uint32_t>(fb[i])) return false;
    }
    return a.has_world == b.has_world && a.source == b.source;
}
} // namespace

void Ge::decode_batch(const std::uint8_t *base, std::uint32_t vsize, const std::uint32_t *list, unsigned n, std::uint32_t vt,
                      const VertexLayout &l, DecodedVertex *out) const {
    // decode_with adds each part, times its morph weight (1 here), to 0: the same as taking the part as it is, except
    // for a float read from memory (-0 becomes +0, a signalling NaN a quiet one), which keeps the "0.0f +".
    const bool through = (vt & (1u << 23u)) != 0;
    const unsigned tc = vt & 3u, color = (vt >> 2u) & 7u, normal = (vt >> 5u) & 3u, pos = (vt >> 7u) & 3u;
    const unsigned weight = (vt >> 9u) & 3u, weights = ((vt >> 14u) & 7u) + 1u;
    const auto u16 = [](const std::uint8_t *p) {
        std::uint16_t v;
        std::memcpy(&v, p, 2);
        return v;
    };
    const auto u32 = [](const std::uint8_t *p) {
        std::uint32_t v;
        std::memcpy(&v, p, 4);
        return v;
    };
    const auto s8 = [](const std::uint8_t *p) { return static_cast<float>(static_cast<std::int8_t>(*p)); };
    const auto s16 = [&](const std::uint8_t *p) { return static_cast<float>(static_cast<std::int16_t>(u16(p))); };
    const auto f32 = [&](const std::uint8_t *p) { return 0.0f + std::bit_cast<float>(u32(p)); };
    // Calls part(vertex's bytes at `offset`, its DecodedVertex) for each vertex.
    const auto each = [&](unsigned offset, const auto &part) {
        for (unsigned k = 0; k < n; ++k) part(base + static_cast<std::size_t>(list[k]) * vsize + offset, out[k]);
    };
    for (unsigned k = 0; k < n; ++k) out[k] = DecodedVertex{};
    switch (weight) {
    case 1: each(l.weight_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < weights; ++i) o.weights[i] = static_cast<float>(p[i]) / 128.0f; }); break;
    case 2: each(l.weight_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < weights; ++i) o.weights[i] = static_cast<float>(u16(p + i * 2u)) / 32768.0f; }); break;
    case 3: each(l.weight_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < weights; ++i) o.weights[i] = f32(p + i * 4u); }); break;
    default: break;
    }
    switch (tc) {
    case 1:
        if (through) each(l.tc_offset, [&](const std::uint8_t *p, DecodedVertex &o) { o.uv[0] = static_cast<float>(p[0]); o.uv[1] = static_cast<float>(p[1]); });
        else each(l.tc_offset, [&](const std::uint8_t *p, DecodedVertex &o) { o.uv[0] = static_cast<float>(p[0]) / 128.0f; o.uv[1] = static_cast<float>(p[1]) / 128.0f; });
        break;
    case 2:
        if (through) each(l.tc_offset, [&](const std::uint8_t *p, DecodedVertex &o) { o.uv[0] = static_cast<float>(u16(p)); o.uv[1] = static_cast<float>(u16(p + 2)); });
        else each(l.tc_offset, [&](const std::uint8_t *p, DecodedVertex &o) { o.uv[0] = static_cast<float>(u16(p)) / 32768.0f; o.uv[1] = static_cast<float>(u16(p + 2)) / 32768.0f; });
        break;
    case 3: each(l.tc_offset, [&](const std::uint8_t *p, DecodedVertex &o) { o.uv[0] = f32(p); o.uv[1] = f32(p + 4); }); break;
    default: break;
    }
    if (color == 7) {
        each(l.color_offset, [&](const std::uint8_t *p, DecodedVertex &o) { unpack(u32(p), o.color); o.has_color = true; });
    } else if (color != 0) {
        each(l.color_offset, [&](const std::uint8_t *p, DecodedVertex &o) { unpack(decode16(u16(p), color - 4u), o.color); o.has_color = true; });
    }
    switch (normal) {
    case 1: each(l.normal_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < 3; ++i) o.normal[i] = s8(p + i) / 128.0f; o.has_normal = true; }); break;
    case 2: each(l.normal_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < 3; ++i) o.normal[i] = s16(p + i * 2u) / 32768.0f; o.has_normal = true; }); break;
    case 3: each(l.normal_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < 3; ++i) o.normal[i] = f32(p + i * 4u); o.has_normal = true; }); break;
    default: break;
    }
    switch (pos) {
    case 1:
        if (through) each(l.pos_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < 3; ++i) o.pos[i] = s8(p + i); });
        else each(l.pos_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < 3; ++i) o.pos[i] = s8(p + i) / 128.0f; });
        break;
    case 2:
        if (through) each(l.pos_offset, [&](const std::uint8_t *p, DecodedVertex &o) { o.pos[0] = s16(p); o.pos[1] = s16(p + 2); o.pos[2] = static_cast<float>(u16(p + 4)); });
        else each(l.pos_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < 3; ++i) o.pos[i] = s16(p + i * 2u) / 32768.0f; });
        break;
    default: each(l.pos_offset, [&](const std::uint8_t *p, DecodedVertex &o) { for (unsigned i = 0; i < 3; ++i) o.pos[i] = f32(p + i * 4u); }); break;
    }
}

void Ge::fetch_vertices(Gathered &draw, unsigned index_format, std::uint32_t vsize, const Layout &l) {
    const std::uint32_t vt = regs_[kVertexType], vaddr = draw.vaddr, iaddr = draw.iaddr;
    const unsigned count = draw.count;
    draw.refs_at = static_cast<std::uint32_t>(refs_used_);
    refs_used_ += count;
    if (refs_.size() < refs_used_) refs_.resize(refs_used_ * 2u);
    std::uint32_t *const refs = refs_.data() + draw.refs_at;
    const auto first = static_cast<std::uint32_t>(made_);
    indices_.resize(count);
    std::uint32_t highest = 0;
    const unsigned index_bytes = index_format == 1 ? 1u : index_format == 2 ? 2u : 4u;
    const std::uint8_t *index_host = index_format != 0 && count != 0 ? host(iaddr, count * index_bytes) : nullptr;
    for (unsigned i = 0; i < count; ++i) {
        std::uint32_t index = i;
        if (index_host != nullptr) {
            if (index_format == 1) {
                index = index_host[i];
            } else if (index_format == 2) {
                std::uint16_t v;
                std::memcpy(&v, index_host + i * 2u, 2);
                index = v;
            } else {
                std::memcpy(&index, index_host + i * 4u, 4);
            }
        } else if (index_format == 1) {
            index = rd8(iaddr + i);
        } else if (index_format == 2) {
            index = rd16(iaddr + i * 2u);
        } else if (index_format == 3) {
            index = rd32(iaddr + i * 4u);
        }
        indices_[i] = index;
        highest = std::max(highest, index);
    }
    // All of the vertices read in host memory (the common case): no checks per part.
    const std::uint64_t span = (static_cast<std::uint64_t>(highest) + 1u) * vsize;
    const std::uint8_t *base = count != 0 && span <= 0x01000000u ? host(vaddr, static_cast<std::uint32_t>(span)) : nullptr;
    // Most draws are a few vertices that share none (Monster Hunter: under 5 a draw, 95% of indices used once): the
    // bookkeeping is only worth it for bigger ones.
    const std::uint32_t *make = indices_.data();
    unsigned n = count;
    if (base != nullptr && index_format != 0 && count >= 16u && highest < 4u * count + 64u) {
        slot_of_.assign(highest + 1u, -1);
        unique_.clear();
        for (unsigned i = 0; i < count; ++i) {
            std::int32_t &slot = slot_of_[indices_[i]];
            if (slot < 0) {
                slot = static_cast<std::int32_t>(unique_.size());
                unique_.push_back(indices_[i]);
            }
            refs[i] = first + static_cast<std::uint32_t>(slot);
        }
        make = unique_.data();
        n = static_cast<unsigned>(unique_.size());
    } else {
        for (unsigned i = 0; i < count; ++i) refs[i] = first + i;
    }
    made_ += n;
    if (decoded_.size() < made_) {
        decoded_.resize(made_ * 2u);
        sources_.resize(made_ * 2u);
        verts_.resize(made_ * 2u);
        points_.resize(made_ * 2u);
    }
    DecodedVertex *const out = decoded_.data() + first;
    for (unsigned k = 0; k < n; ++k) sources_[first + k] = vaddr + make[k] * vsize;
    if (base == nullptr) {
        for (unsigned k = 0; k < n; ++k) out[k] = decode_vertex(vaddr + make[k] * vsize);
    } else if (((vt >> 18u) & 7u) == 0) {
        decode_batch(base, vsize, make, n, vt, l, out);
    } else {
        for (unsigned k = 0; k < n; ++k) out[k] = decode_with(HostRead{base + static_cast<std::size_t>(make[k]) * vsize}, vt, l);
    }
}

// MHF_GE_CHECK=1: every vertex of the gathered commands again the plain way, and what differs (or what the game changed
// while it was drawn).
void Ge::check_vertices(bool through) const {
    thread_local std::uint64_t commands = 0, groups = 0, vertices = 0, differ = 0;
    ++groups;
    commands += gathered_.size();
    vertices += made_;
    for (std::size_t k = 0; k < made_; ++k) {
        Vertex plain = transform(decode_vertex(sources_[k]));
        plain.source = sources_[k];
        bool same = same_vertex(plain, verts_[k]);
        if (!through && backend_ != nullptr) {
            const ScreenPoint p = screen_point(plain);
            same = same && std::memcmp(&p, &points_[k], sizeof p) == 0;
        }
        if (!same && differ++ < 20) std::fprintf(stderr, "[ge] check: the vertex at %08X (type %08X) differs\n", sources_[k], regs_[kVertexType]);
    }
    if ((groups & 0x3FFFu) == 0) {
        std::fprintf(stderr, "[ge] check: %llu commands in %llu groups, %llu vertices, %llu differ\n", static_cast<unsigned long long>(commands),
                     static_cast<unsigned long long>(groups), static_cast<unsigned long long>(vertices), static_cast<unsigned long long>(differ));
    }
}

// ---------------------------------------------------------------- transform and lighting

void Ge::prepare_lighting() {
    LightSetup &s = light_setup_;
    unpack(regs_[kMaterialAmbient] | (regs_[kMaterialAlpha] << 24u), s.ambient);
    unpack(regs_[kMaterialDiffuse], s.diffuse);
    unpack(regs_[kMaterialSpecular], s.specular);
    unpack(regs_[kMaterialEmissive], s.emissive);
    unpack(regs_[kAmbientColor] | (regs_[kAmbientAlpha] << 24u), s.global);
    s.update = regs_[kMaterialUpdate];
    s.reverse_normal = (regs_[kReverseNormal] & 1u) != 0;
    s.shininess = float24(regs_[kMaterialSpecularCoef]);
    s.separate = (regs_[kLightMode] & 1u) != 0;
    for (unsigned i = 0; i < 4; ++i) {
        LightSetup::Light &l = s.lights[i];
        l.on = (regs_[kLightEnable0 + i] & 1u) != 0;
        if (!l.on) continue;
        const std::uint32_t type = regs_[kLightType0 + i];
        l.kind = (type >> 8u) & 3u; // 0 directional, 1 point, 2 spot
        l.comp = type & 3u;         // 0 diffuse, 1 diffuse+specular, 2 powered diffuse
        for (unsigned c = 0; c < 3; ++c) {
            l.lp[c] = float24(regs_[kLightPos0 + i * 3 + c]);
            l.ld[c] = float24(regs_[kLightDir0 + i * 3 + c]);
            l.att[c] = float24(regs_[kLightAtt0 + i * 3 + c]);
        }
        l.cutoff = float24(regs_[kLightSpotCutoff0 + i]);
        l.spot_exp = float24(regs_[kLightSpotExp0 + i]);
        unpack(regs_[kLightColor0 + i * 3 + 0], l.lac);
        unpack(regs_[kLightColor0 + i * 3 + 1], l.ldc);
        unpack(regs_[kLightColor0 + i * 3 + 2], l.lsc);
        std::copy(l.lp, l.lp + 3, l.direction);
        const float ll = std::sqrt(l.direction[0] * l.direction[0] + l.direction[1] * l.direction[1] + l.direction[2] * l.direction[2]);
        if (ll > 0) for (float &c : l.direction) c /= ll;
    }
}

void Ge::light(const float wp[3], const float wn[3], Vertex &out, const DecodedVertex &in) const {
    const LightSetup &s = light_setup_;
    float vc[4] = {in.color[0], in.color[1], in.color[2], in.color[3]};
    const std::uint32_t update = in.has_color ? s.update : 0u;
    float ambient[4], diffuse[4], specular[4];
    std::copy(s.ambient, s.ambient + 4, ambient);
    std::copy(s.diffuse, s.diffuse + 4, diffuse);
    std::copy(s.specular, s.specular + 4, specular);
    const float *emissive = s.emissive, *global = s.global;
    if ((update & 1u) != 0) std::copy(vc, vc + 4, ambient);
    if ((update & 2u) != 0) std::copy(vc, vc + 4, diffuse);
    if ((update & 4u) != 0) std::copy(vc, vc + 4, specular);

    float r = emissive[0] + global[0] * ambient[0] / 255.0f;
    float g = emissive[1] + global[1] * ambient[1] / 255.0f;
    float b = emissive[2] + global[2] * ambient[2] / 255.0f;
    float sr = 0, sg = 0, sb = 0;
    const float a = global[3] * ambient[3] / 255.0f;
    float n[3] = {wn[0], wn[1], wn[2]};
    const float nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (nl > 0) for (float &c : n) c /= nl;
    if (s.reverse_normal) for (float &c : n) c = -c;
    const float shininess = s.shininess;

    for (unsigned i = 0; i < 4; ++i) {
        const LightSetup::Light &l = s.lights[i];
        if (!l.on) continue;
        float L[3];
        float attenuation = 1.0f;
        if (l.kind == 0) {
            std::copy(l.direction, l.direction + 3, L);
        } else {
            for (unsigned c = 0; c < 3; ++c) L[c] = l.lp[c] - wp[c];
            const float d = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
            const float denom = l.att[0] + l.att[1] * d + l.att[2] * d * d;
            attenuation = denom > 0 ? std::min(1.0f, 1.0f / denom) : 1.0f;
            const float ll = std::sqrt(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
            if (ll > 0) for (float &c : L) c /= ll;
        }
        if (l.kind == 2) {
            const float *ld = l.ld;
            const float dl = std::sqrt(ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2]);
            float spot = dl > 0 ? -(L[0] * ld[0] + L[1] * ld[1] + L[2] * ld[2]) / dl : 0.0f;
            spot = spot >= l.cutoff ? std::pow(std::max(spot, 0.0f), l.spot_exp) : 0.0f;
            attenuation *= spot;
        }
        const float *lac = l.lac, *ldc = l.ldc, *lsc = l.lsc;
        float dot = std::max(0.0f, n[0] * L[0] + n[1] * L[1] + n[2] * L[2]);
        if (l.comp == 2) dot = std::pow(dot, shininess);
        r += attenuation * (lac[0] * ambient[0] + ldc[0] * diffuse[0] * dot) / 255.0f;
        g += attenuation * (lac[1] * ambient[1] + ldc[1] * diffuse[1] * dot) / 255.0f;
        b += attenuation * (lac[2] * ambient[2] + ldc[2] * diffuse[2] * dot) / 255.0f;
        if (l.comp == 1 && dot > 0) {
            float h[3] = {L[0], L[1], L[2] + 1.0f};
            const float hl = std::sqrt(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]);
            const float sp = hl > 0 ? std::pow(std::max(0.0f, (n[0] * h[0] + n[1] * h[1] + n[2] * h[2]) / hl), shininess)
                                    : 0.0f;
            sr += attenuation * lsc[0] * specular[0] * sp / 255.0f;
            sg += attenuation * lsc[1] * specular[1] * sp / 255.0f;
            sb += attenuation * lsc[2] * specular[2] * sp / 255.0f;
        }
    }
    if (!s.separate) {
        r += sr; g += sg; b += sb;
        sr = sg = sb = 0;
    }
    out.r = std::min(r, 255.0f);
    out.g = std::min(g, 255.0f);
    out.b = std::min(b, 255.0f);
    out.a = std::min(a, 255.0f);
    out.sr = std::min(sr, 255.0f);
    out.sg = std::min(sg, 255.0f);
    out.sb = std::min(sb, 255.0f);
}

void Ge::prepare_transform() {
    TransformSetup &s = transform_setup_;
    const std::uint32_t vt = regs_[kVertexType];
    s.through = (vt & (1u << 23u)) != 0;
    s.skinned = ((vt >> 9u) & 3u) != 0;
    s.bones = ((vt >> 14u) & 7u) + 1u;
    s.lighting = (regs_[kLightingEnable] & 1u) != 0;
    s.fog = (regs_[kFogEnable] & 1u) != 0;
    s.texgen = (regs_[kTexMapMode] & 3u) == 1;
    s.texgen_source = (regs_[kTexMapMode] >> 8u) & 3u;
    s.scale_u = float24(regs_[kTexScaleU]);
    s.scale_v = float24(regs_[kTexScaleV]);
    s.offset_u = float24(regs_[kTexOffsetU]);
    s.offset_v = float24(regs_[kTexOffsetV]);
    s.fog_end = float24(regs_[kFog1]);
    s.fog_slope = float24(regs_[kFog2]);
    unpack(regs_[kMaterialAmbient] | (regs_[kMaterialAlpha] << 24u), s.material);
}

Vertex Ge::transform(const DecodedVertex &in) const {
    const TransformSetup &s = transform_setup_;
    Vertex out;
    if (s.through) {
        out.x = in.pos[0];
        out.y = in.pos[1];
        out.z = in.pos[2];
        out.w = 1.0f;
        out.u = in.uv[0];
        out.v = in.uv[1];
        if (in.has_color) {
            out.r = in.color[0]; out.g = in.color[1]; out.b = in.color[2]; out.a = in.color[3];
        } else {
            out.r = s.material[0]; out.g = s.material[1]; out.b = s.material[2]; out.a = s.material[3];
        }
        return out;
    }
    // Skinning. The normal only matters to lighting (texture mapping from normals takes them as they are decoded).
    float model[3] = {in.pos[0], in.pos[1], in.pos[2]};
    float normal[3] = {in.normal[0], in.normal[1], in.normal[2]};
    if (s.skinned) {
        float p[3] = {0, 0, 0}, nn[3] = {0, 0, 0};
        for (unsigned i = 0; i < s.bones; ++i) {
            float tp[3];
            mul43(bones_[i], in.pos, tp);
            for (int c = 0; c < 3; ++c) p[c] += tp[c] * in.weights[i];
            if (!s.lighting) continue;
            float tn[3];
            mul43(bones_[i], in.normal, tn, 0.0f);
            for (int c = 0; c < 3; ++c) nn[c] += tn[c] * in.weights[i];
        }
        std::copy(p, p + 3, model);
        std::copy(nn, nn + 3, normal);
    }
    float world[3], view[3];
    mul43(world_, model, world);
    mul43(view_, world, view);
    const float v4[4] = {view[0], view[1], view[2], 1.0f};
    float clip[4];
    mul44(proj_, v4, clip);
    out.x = clip[0]; out.y = clip[1]; out.z = clip[2]; out.w = clip[3];
    std::copy(world, world + 3, out.world);
    out.has_world = true;

    // Texture coordinates.
    if (s.texgen) {
        const std::uint32_t source = s.texgen_source; // 0 position, 1 uv, 2 normalized normal, 3 normal
        float src[3] = {model[0], model[1], model[2]};
        if (source == 1) { src[0] = in.uv[0]; src[1] = in.uv[1]; src[2] = 0; }
        if (source >= 2) std::copy(in.normal, in.normal + 3, src);
        float t[3];
        mul43(texgen_, src, t);
        out.u = t[2] != 0 ? t[0] / t[2] : t[0];
        out.v = t[2] != 0 ? t[1] / t[2] : t[1];
    } else {
        out.u = in.uv[0] * s.scale_u + s.offset_u;
        out.v = in.uv[1] * s.scale_v + s.offset_v;
    }

    // Color.
    if (s.lighting) {
        float wn[3];
        mul43(world_, normal, wn, 0.0f);
        light(world, wn, out, in);
    } else if (in.has_color) {
        out.r = in.color[0]; out.g = in.color[1]; out.b = in.color[2]; out.a = in.color[3];
    } else {
        out.r = s.material[0]; out.g = s.material[1]; out.b = s.material[2]; out.a = s.material[3];
    }
    // Fog factor from view-space depth.
    if (s.fog) out.fog = std::clamp((view[2] + s.fog_end) * s.fog_slope, 0.0f, 1.0f);
    return out;
}

Vertex Ge::to_screen(const Vertex &c) const {
    Vertex s = c;
    const float inv_w = c.w != 0 ? 1.0f / c.w : 1.0f;
    const float offset_x = static_cast<float>(regs_[kOffsetX] & 0xFFFFu) / 16.0f;
    const float offset_y = static_cast<float>(regs_[kOffsetY] & 0xFFFFu) / 16.0f;
    s.x = c.x * inv_w * float24(regs_[kViewportXScale]) + float24(regs_[kViewportXCenter]) - offset_x;
    s.y = c.y * inv_w * float24(regs_[kViewportYScale]) + float24(regs_[kViewportYCenter]) - offset_y;
    s.z = c.z * inv_w * float24(regs_[kViewportZScale]) + float24(regs_[kViewportZCenter]);
    s.w = inv_w; // keep 1/w for perspective-correct interpolation
    return s;
}

// ---------------------------------------------------------------- primitives

// Where a transformed vertex lands: to_screen, draw_triangle's test of it, and its colours as a backend keeps them.
ScreenPoint Ge::screen_point(const Vertex &v) const {
    const Vertex s = to_screen(v);
    const float sx = s.x + static_cast<float>(regs_[kOffsetX] & 0xFFFFu) / 16.0f, sy = s.y + static_cast<float>(regs_[kOffsetY] & 0xFFFFu) / 16.0f;
    ScreenPoint p;
    p.x = s.x;
    p.y = s.y;
    p.z = s.z;
    p.inv_w = s.w;
    p.color = pack(v.r, v.g, v.b, v.a);
    p.specular = pack(v.sr, v.sg, v.sb, 0.0f);
    const bool held = guard_band_.holds(sx, sy);
    p.place = !(v.z > -v.w && v.w > 0.0f) ? ScreenPoint::Behind : held ? ScreenPoint::Held : ScreenPoint::Outside;
    return p;
}

void Ge::draw_primitive(std::uint32_t data) {
    const unsigned count = data & 0xFFFFu;
    const unsigned index_format = (regs_[kVertexType] >> 11u) & 3u;
    Gathered draw;
    draw.vaddr = regs_[kVaddr];
    draw.iaddr = regs_[kIaddr];
    draw.count = count;
    draw.type = static_cast<std::uint8_t>((data >> 16u) & 7u);
    ++stats_.primitives;
    stats_.vertices += count;
    // The vertex (or index) pointer advances past what is consumed.
    if (index_format == 0) regs_[kVaddr] = draw.vaddr + count * vertex_size();
    else regs_[kIaddr] = draw.iaddr + count * (index_format == 1 ? 1u : index_format == 2 ? 2u : 4u);
    gathered_.push_back(draw);
    gathered_vertices_ += count;
    if (gathered_vertices_ >= 2048u) draw_gathered(); // the work stays within the processor's cache
}

void Ge::draw_gathered() {
    const std::uint32_t vt = regs_[kVertexType];
    const unsigned index_format = (vt >> 11u) & 3u;
    const bool through = (vt & (1u << 23u)) != 0;
    const std::uint32_t vsize = vertex_size();
    // Timing the drawing commands costs two clock reads each (a system call on some consoles): only with MHF_GE_TIMES.
    static const bool timed = std::getenv("MHF_GE_TIMES") != nullptr;
    const auto t_start = timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    guard_band_ = backend_ != nullptr ? backend_->guard_band() : GuardBand{};
    prepare_transform(); // once for all of them (see TransformSetup and LightSetup)
    if (!through && transform_setup_.lighting) prepare_lighting();
    const Layout layout = layout_for(vt);
    made_ = refs_used_ = 0;
    for (Gathered &draw : gathered_) fetch_vertices(draw, index_format, vsize, layout);
    if (through || reference_vertices_) {
        for (std::size_t k = 0; k < made_; ++k) {
            verts_[k] = transform(decoded_[k]);
            verts_[k].source = sources_[k];
            if (!through && backend_ != nullptr) points_[k] = screen_point(verts_[k]);
        }
    } else {
        transform_lanes(decoded_.data(), sources_.data(), static_cast<unsigned>(made_), verts_.data(), backend_ != nullptr ? points_.data() : nullptr);
    }
    static const bool check = std::getenv("MHF_GE_CHECK") != nullptr;
    if (check) check_vertices(through);
    const auto t_vertices = timed ? std::chrono::steady_clock::now() : t_start;

    DrawInfo info;
    if (backend_ != nullptr) {
        info.vertex_type = vt;
        info.texture_address = (regs_[kTextureMapEnable] & 1u) != 0
                                   ? (regs_[kTexAddr0] & 0xFFFFF0u) | ((regs_[kTexBufWidth0] & 0x0F0000u) << 8u)
                                   : 0u;
        info.layer = layer_;
        info.through = through;
        info.clear = (regs_[kClearMode] & 1u) != 0;
        info.target = regs_[kFramebufPtr] & 0x1FFFF0u;
        info.world = world_.m;
        info.view = view_.m;
        info.projection = proj_.m;
        info.viewport = {float24(regs_[kViewportXScale]), float24(regs_[kViewportYScale]), float24(regs_[kViewportZScale]),
                         float24(regs_[kViewportXCenter]), float24(regs_[kViewportYCenter]), float24(regs_[kViewportZCenter]),
                         static_cast<float>(regs_[kOffsetX] & 0xFFFFu) / 16.0f, static_cast<float>(regs_[kOffsetY] & 0xFFFFu) / 16.0f};
    }
    for (const Gathered &draw : gathered_) {
        if (backend_ != nullptr) {
            info.vertex_address = draw.vaddr;
            info.index_address = index_format != 0 ? draw.iaddr : 0u;
            info.count = draw.count;
            info.primitive = draw.type;
            backend_->draw_started(info);
            info.same_state = true;
        }
        assemble(draw, through);
    }
    if (timed) {
        const auto t_end = std::chrono::steady_clock::now();
        stats_.transform_ns += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t_vertices - t_start).count());
        stats_.assemble_ns += static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t_end - t_vertices).count());
        ++stats_.groups;
        stats_.made += made_;
    }
    gathered_.clear();
    gathered_vertices_ = 0;
}

// A command's primitives from its vertices.
void Ge::assemble(const Gathered &draw, bool through) {
    const unsigned count = draw.count;
    const Vertex *const verts = verts_.data();
    const std::uint32_t *const refs = refs_.data() + draw.refs_at;
    auto vertex = [&](unsigned i) -> const Vertex & { return verts[refs[i]]; };
    // Each triangle's vertices, by type.
    const auto each_triangle = [&](const auto &tri) {
        if (draw.type == 3) {
            for (unsigned i = 0; i + 2 < count; i += 3) tri(i, i + 1, i + 2);
        } else if (draw.type == 4) {
            for (unsigned i = 0; i + 2 < count; ++i) {
                if ((i & 1u) == 0) tri(i, i + 1, i + 2);
                else tri(i + 1, i, i + 2);
            }
        } else {
            for (unsigned i = 1; i + 1 < count; ++i) tri(0, i, i + 1);
        }
    };
    switch (draw.type) {
    case 0:
        for (unsigned i = 0; i < count; ++i) draw_point(through ? vertex(i) : to_screen(vertex(i)));
        break;
    case 1:
        for (unsigned i = 0; i + 1 < count; i += 2)
            draw_line(through ? vertex(i) : to_screen(vertex(i)), through ? vertex(i + 1) : to_screen(vertex(i + 1)));
        break;
    case 2:
        for (unsigned i = 0; i + 1 < count; ++i)
            draw_line(through ? vertex(i) : to_screen(vertex(i)), through ? vertex(i + 1) : to_screen(vertex(i + 1)));
        break;
    case 3:
    case 4:
    case 5:
        if (through) {
            each_triangle([&](unsigned a, unsigned b, unsigned c) { draw_triangle_screen(vertex(a), vertex(b), vertex(c)); });
            break;
        }
        if (count < 3u) break;
        if (backend_ != nullptr) {
            const std::size_t triangles = draw.type == 3 ? count / 3u : count - 2u;
            if (corners_.size() < 3u * triangles) corners_.resize(6u * triangles);
            std::uint32_t *at = corners_.data();
            each_triangle([&](unsigned a, unsigned b, unsigned c) {
                *at++ = refs[a];
                *at++ = refs[b];
                *at++ = refs[c];
            });
            stats_.triangles += triangles;
            if (backend_->triangles(*this, verts, points_.data(), corners_.data(), triangles)) break;
        }
        each_triangle([&](unsigned a, unsigned b, unsigned c) { draw_triangle(vertex(a), vertex(b), vertex(c)); });
        break;
    case 6:
        for (unsigned i = 0; i + 1 < count; i += 2)
            draw_sprite(through ? vertex(i) : to_screen(vertex(i)), through ? vertex(i + 1) : to_screen(vertex(i + 1)));
        break;
    default:
        break;
    }
}

void Ge::draw_bezier_or_spline(std::uint32_t cmd, std::uint32_t) {
    static std::atomic<bool> said{false}; // once per process
    if (!said.exchange(true, std::memory_order_relaxed)) {
        std::fprintf(stderr, "[ge] %s patches are not drawn yet\n", cmd == kBezier ? "Bezier" : "spline");
    }
}

// Like the PSP: a triangle is clipped only against the near plane (clip-space z = -w); any other vertex must land
// inside the GE's 4096x4096 screen coordinate space (before the screen offset), or the whole triangle is dropped. A backend
// that draws a wider picture has a larger space (guard_band.hpp).
// Games rely on this culling: the alternative (clipping at w ~ 0) produces huge stretched triangles.
void Ge::draw_triangle(const Vertex &a, const Vertex &b, const Vertex &c) {
    if (backend_ != nullptr) backend_->triangle_unclipped(*this, a, b, c);
    clip_triangle(a, b, c);
}

void Ge::clip_triangle(const Vertex &a, const Vertex &b, const Vertex &c) {
    const Vertex *const in[3] = {&a, &b, &c};
    const float offset_x = static_cast<float>(regs_[kOffsetX] & 0xFFFFu) / 16.0f;
    const float offset_y = static_cast<float>(regs_[kOffsetY] & 0xFFFFu) / 16.0f;
    bool any_clipped = false;
    Vertex screen[3]; // each vertex is taken to the screen once: for the guard band test and, unclipped, for drawing
    for (int i = 0; i < 3; ++i) {
        const Vertex &v = *in[i];
        const bool inside = v.z > -v.w && v.w > 0.0f;
        if (!inside) {
            any_clipped = true;
            continue;
        }
        screen[i] = to_screen(v);
        const float sx = screen[i].x + offset_x, sy = screen[i].y + offset_y;
        if (!guard_band_.holds(sx, sy)) return left_out(a, b, c);
    }
    if (!any_clipped) {
        draw_triangle_screen(screen[0], screen[1], screen[2]);
        return;
    }
    Vertex out[4];
    int n = 0;
    for (int i = 0; i < 3; ++i) {
        const Vertex &p = *in[i];
        const Vertex &q = *in[(i + 1) % 3];
        const float dp = p.z + p.w, dq = q.z + q.w; // signed distance to the near plane
        const bool pin = dp > 0.0f && p.w > 0.0f, qin = dq > 0.0f && q.w > 0.0f;
        if (pin) out[n++] = p;
        if (pin != qin && dp != dq) {
            Vertex v = lerp(p, q, dp / (dp - dq));
            if (v.w <= 0.0f) continue;
            out[n++] = v;
        }
    }
    if (n < 3) return;
    Vertex s[4];
    for (int i = 0; i < n; ++i) s[i] = to_screen(out[i]);
    draw_triangle_screen(s[0], s[1], s[2]);
    if (n == 4) draw_triangle_screen(s[0], s[2], s[3]);
}

void Ge::draw_triangle_screen(const Vertex &a, const Vertex &b, const Vertex &c) {
    if (backend_ != nullptr) {
        backend_->triangle(*this, a, b, c);
        return;
    }
    const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    if (area == 0.0f || !std::isfinite(area)) return;
    // Culling is left to depth testing for now; the PSP's face orientation rule needs checking on hardware.
    const int sx1 = static_cast<int>(regs_[kScissor1] & 0x3FFu), sy1 = static_cast<int>((regs_[kScissor1] >> 10u) & 0x3FFu);
    const int sx2 = static_cast<int>(regs_[kScissor2] & 0x3FFu), sy2 = static_cast<int>((regs_[kScissor2] >> 10u) & 0x3FFu);
    const int minx = std::max(sx1, static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))));
    const int maxx = std::min(sx2, static_cast<int>(std::ceil(std::max({a.x, b.x, c.x}))));
    const int miny = std::max(sy1, static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))));
    const int maxy = std::min(sy2, static_cast<int>(std::ceil(std::max({a.y, b.y, c.y}))));
    if (minx > maxx || miny > maxy) return;
    const bool flat = (regs_[kShadeMode] & 1u) == 0;
    const bool through = (regs_[kVertexType] & (1u << 23u)) != 0;
    const float inv_area = 1.0f / area;
    for (int y = miny; y <= maxy; ++y) {
        for (int x = minx; x <= maxx; ++x) {
            const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
            float w0 = ((b.x - px) * (c.y - py) - (b.y - py) * (c.x - px)) * inv_area;
            float w1 = ((c.x - px) * (a.y - py) - (c.y - py) * (a.x - px)) * inv_area;
            float w2 = 1.0f - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            const float z = w0 * a.z + w1 * b.z + w2 * c.z;
            // Perspective-correct attributes (w holds 1/w; through mode has w = 1).
            float p0 = w0, p1 = w1, p2 = w2;
            if (!through) {
                const float q = w0 * a.w + w1 * b.w + w2 * c.w;
                if (q != 0) {
                    p0 = w0 * a.w / q;
                    p1 = w1 * b.w / q;
                    p2 = w2 * c.w / q;
                }
            }
            const float u = p0 * a.u + p1 * b.u + p2 * c.u;
            const float v = p0 * a.v + p1 * b.v + p2 * c.v;
            float color[4], secondary[3];
            if (flat) {
                color[0] = c.r; color[1] = c.g; color[2] = c.b; color[3] = c.a;
                secondary[0] = c.sr; secondary[1] = c.sg; secondary[2] = c.sb;
            } else {
                color[0] = p0 * a.r + p1 * b.r + p2 * c.r;
                color[1] = p0 * a.g + p1 * b.g + p2 * c.g;
                color[2] = p0 * a.b + p1 * b.b + p2 * c.b;
                color[3] = p0 * a.a + p1 * b.a + p2 * c.a;
                secondary[0] = p0 * a.sr + p1 * b.sr + p2 * c.sr;
                secondary[1] = p0 * a.sg + p1 * b.sg + p2 * c.sg;
                secondary[2] = p0 * a.sb + p1 * b.sb + p2 * c.sb;
            }
            const float fog = p0 * a.fog + p1 * b.fog + p2 * c.fog;
            shade_pixel(x, y, z, u, v, color, secondary, fog);
        }
    }
}

void Ge::draw_sprite(const Vertex &a, const Vertex &b) {
    if (backend_ != nullptr) {
        backend_->sprite(*this, a, b);
        return;
    }
    // Rectangle from the top-left vertex to the bottom-right one, with b's color; texture coordinates
    // interpolate linearly across it.
    const int sx1 = static_cast<int>(regs_[kScissor1] & 0x3FFu), sy1 = static_cast<int>((regs_[kScissor1] >> 10u) & 0x3FFu);
    const int sx2 = static_cast<int>(regs_[kScissor2] & 0x3FFu), sy2 = static_cast<int>((regs_[kScissor2] >> 10u) & 0x3FFu);
    const float x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x);
    const float y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y);
    const float u0 = a.x <= b.x ? a.u : b.u, u1 = a.x <= b.x ? b.u : a.u;
    const float v0 = a.y <= b.y ? a.v : b.v, v1 = a.y <= b.y ? b.v : a.v;
    const int ix0 = std::max(sx1, static_cast<int>(std::floor(x0))), ix1 = std::min(sx2, static_cast<int>(std::ceil(x1)) - 1);
    const int iy0 = std::max(sy1, static_cast<int>(std::floor(y0))), iy1 = std::min(sy2, static_cast<int>(std::ceil(y1)) - 1);
    const float color[4] = {b.r, b.g, b.b, b.a};
    const float secondary[3] = {b.sr, b.sg, b.sb};
    const float dx = x1 - x0 != 0 ? x1 - x0 : 1.0f, dy = y1 - y0 != 0 ? y1 - y0 : 1.0f;
    for (int y = iy0; y <= iy1; ++y) {
        const float ty = (static_cast<float>(y) + 0.5f - y0) / dy;
        for (int x = ix0; x <= ix1; ++x) {
            const float tx = (static_cast<float>(x) + 0.5f - x0) / dx;
            shade_pixel(x, y, b.z, u0 + (u1 - u0) * tx, v0 + (v1 - v0) * ty, color, secondary, b.fog);
        }
    }
}

void Ge::draw_line(const Vertex &a, const Vertex &b) {
    if (backend_ != nullptr) {
        // A one-pixel-wide quad along the line.
        const float dx = b.x - a.x, dy = b.y - a.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len <= 0.0f) return;
        const float nx = -dy / len * 0.5f, ny = dx / len * 0.5f;
        Vertex p0 = a, p1 = a, p2 = b, p3 = b;
        for (Vertex *v : {&p0, &p1, &p2, &p3}) v->has_world = false; // offset on screen: cannot be placed again
        p0.x += nx; p0.y += ny; p1.x -= nx; p1.y -= ny;
        p2.x += nx; p2.y += ny; p3.x -= nx; p3.y -= ny;
        backend_->triangle(*this, p0, p1, p2);
        backend_->triangle(*this, p1, p3, p2);
        return;
    }
    const float dx = b.x - a.x, dy = b.y - a.y;
    const int steps = static_cast<int>(std::max(std::fabs(dx), std::fabs(dy)));
    for (int i = 0; i <= steps; ++i) {
        const float t = steps > 0 ? static_cast<float>(i) / static_cast<float>(steps) : 0.0f;
        Vertex p = lerp(a, b, t);
        draw_point(p);
    }
}

void Ge::draw_point(const Vertex &p) {
    if (backend_ != nullptr) {
        Vertex a = p, b = p;
        a.has_world = b.has_world = false;
        b.x += 1.0f;
        b.y += 1.0f;
        backend_->sprite(*this, a, b);
        return;
    }
    const int x = static_cast<int>(p.x), y = static_cast<int>(p.y);
    const int sx1 = static_cast<int>(regs_[kScissor1] & 0x3FFu), sy1 = static_cast<int>((regs_[kScissor1] >> 10u) & 0x3FFu);
    const int sx2 = static_cast<int>(regs_[kScissor2] & 0x3FFu), sy2 = static_cast<int>((regs_[kScissor2] >> 10u) & 0x3FFu);
    if (x < sx1 || x > sx2 || y < sy1 || y > sy2) return;
    const float color[4] = {p.r, p.g, p.b, p.a};
    const float secondary[3] = {p.sr, p.sg, p.sb};
    shade_pixel(x, y, p.z, p.u, p.v, color, secondary, p.fog);
}

// ---------------------------------------------------------------- per-pixel pipeline

void Ge::shade_pixel(int x, int y, float zf, float u, float v, const float color_in[4], const float secondary[3],
                     float fog) {
    if (x < 0 || y < 0 || x >= 1024 || y >= 1024) return;
    ++stats_.pixels;
    const int z = static_cast<int>(std::clamp(zf, 0.0f, 65535.0f));
    const std::uint32_t zbuf = kVram | (regs_[kZbufPtr] & 0x1FFFF0u);
    const std::uint32_t zstride = regs_[kZbufWidth] & 0x7FCu;
    const std::uint32_t zaddr = zbuf + (static_cast<std::uint32_t>(y) * zstride + static_cast<std::uint32_t>(x)) * 2u;
    const bool clear = (regs_[kClearMode] & 1u) != 0;

    if (clear) {
        const std::uint32_t c = pack(color_in[0], color_in[1], color_in[2], color_in[3]);
        std::uint32_t mask = 0;
        if ((regs_[kClearMode] & 0x100u) != 0) mask |= 0x00FFFFFFu;
        if ((regs_[kClearMode] & 0x200u) != 0) mask |= 0xFF000000u;
        if (mask != 0) write_pixel(x, y, c, mask);
        if ((regs_[kClearMode] & 0x400u) != 0 && zstride != 0) wr16(zaddr, static_cast<std::uint16_t>(z));
        return;
    }

    // Depth range.
    const int minz = static_cast<int>(regs_[kMinZ] & 0xFFFFu), maxz = static_cast<int>(regs_[kMaxZ] & 0xFFFFu);
    const bool through = (regs_[kVertexType] & (1u << 23u)) != 0;
    if (!through && maxz != 0 && (z < minz || z > maxz)) return;

    float c[4] = {color_in[0], color_in[1], color_in[2], color_in[3]};
    if ((regs_[kTextureMapEnable] & 1u) != 0) {
        float t[4];
        if (through) {
            const std::uint32_t size = regs_[kTexSize0];
            const float w = static_cast<float>(1u << (size & 0xFu)), h = static_cast<float>(1u << ((size >> 8u) & 0xFu));
            sample_texture(u / w, v / h, t);
        } else {
            sample_texture(u, v, t);
        }
        const std::uint32_t func = regs_[kTexFunc];
        const bool rgba = (func & 0x100u) != 0;
        float env[4];
        unpack(regs_[kTexEnvColor], env);
        switch (func & 7u) {
        case 0: // modulate
            for (int i = 0; i < 3; ++i) c[i] = c[i] * t[i] / 255.0f;
            if (rgba) c[3] = c[3] * t[3] / 255.0f;
            break;
        case 1: // decal
            for (int i = 0; i < 3; ++i) c[i] = rgba ? (c[i] * (255.0f - t[3]) + t[i] * t[3]) / 255.0f : t[i];
            break;
        case 2: // blend with the environment color
            for (int i = 0; i < 3; ++i) c[i] = (c[i] * (255.0f - t[i]) + env[i] * t[i]) / 255.0f;
            if (rgba) c[3] = c[3] * t[3] / 255.0f;
            break;
        case 3: // replace
            for (int i = 0; i < 3; ++i) c[i] = t[i];
            if (rgba) c[3] = t[3];
            break;
        default: // add
            for (int i = 0; i < 3; ++i) c[i] = c[i] + t[i];
            if (rgba) c[3] = c[3] * t[3] / 255.0f;
            break;
        }
        if ((func & 0x10000u) != 0) for (int i = 0; i < 3; ++i) c[i] *= 2.0f;
    }
    for (int i = 0; i < 3; ++i) c[i] = std::min(255.0f, c[i] + secondary[i]);
    if ((regs_[kFogEnable] & 1u) != 0 && !through) {
        float fc[4];
        unpack(regs_[kFogColor], fc);
        for (int i = 0; i < 3; ++i) c[i] = c[i] * fog + fc[i] * (1.0f - fog);
    }

    // Alpha test.
    if ((regs_[kAlphaTestEnable] & 1u) != 0) {
        const std::uint32_t at = regs_[kAlphaTest];
        const int mask = static_cast<int>((at >> 16u) & 0xFFu);
        const int ref = static_cast<int>((at >> 8u) & 0xFFu) & mask;
        const int a = static_cast<int>(std::clamp(c[3], 0.0f, 255.0f)) & mask;
        if (!compare(at, a, ref)) return;
    }
    // Depth test.
    if ((regs_[kZTestEnable] & 1u) != 0 && zstride != 0) {
        const int stored = rd16(zaddr);
        if (!compare(regs_[kZTest], z, stored)) return;
        if ((regs_[kZWriteDisable] & 1u) == 0) wr16(zaddr, static_cast<std::uint16_t>(z));
    }

    // Blending.
    if ((regs_[kAlphaBlendEnable] & 1u) != 0) {
        float d[4];
        unpack(read_pixel(x, y), d);
        const std::uint32_t mode = regs_[kBlendMode];
        const float sa = c[3] / 255.0f, da = d[3] / 255.0f;
        auto factor = [&](unsigned f, bool is_a, float out[3]) {
            float fix[4];
            unpack(is_a ? regs_[kBlendFixedA] : regs_[kBlendFixedB], fix);
            const float *other = is_a ? d : c; // "color" factors use the other side's color
            switch (f) {
            case 0: for (int i = 0; i < 3; ++i) out[i] = other[i] / 255.0f; break;
            case 1: for (int i = 0; i < 3; ++i) out[i] = 1.0f - other[i] / 255.0f; break;
            case 2: out[0] = out[1] = out[2] = sa; break;
            case 3: out[0] = out[1] = out[2] = 1.0f - sa; break;
            case 4: out[0] = out[1] = out[2] = da; break;
            case 5: out[0] = out[1] = out[2] = 1.0f - da; break;
            case 6: out[0] = out[1] = out[2] = 2.0f * sa; break;
            case 7: out[0] = out[1] = out[2] = 1.0f - 2.0f * sa; break;
            case 8: out[0] = out[1] = out[2] = 2.0f * da; break;
            case 9: out[0] = out[1] = out[2] = 1.0f - 2.0f * da; break;
            default: for (int i = 0; i < 3; ++i) out[i] = fix[i] / 255.0f; break;
            }
        };
        float fa[3], fb[3];
        factor(mode & 0xFu, true, fa);
        factor((mode >> 4u) & 0xFu, false, fb);
        for (int i = 0; i < 3; ++i) {
            const float s = c[i] * fa[i], dd = d[i] * fb[i];
            switch ((mode >> 8u) & 0xFu) {
            case 0: c[i] = s + dd; break;
            case 1: c[i] = s - dd; break;
            case 2: c[i] = dd - s; break;
            case 3: c[i] = std::min(c[i], d[i]); break;
            case 4: c[i] = std::max(c[i], d[i]); break;
            default: c[i] = std::fabs(c[i] - d[i]); break;
            }
        }
    }
    // The alpha channel holds stencil on the PSP; without stencil emulation keep what the fragment says.
    const std::uint32_t rgb_mask = ~regs_[kMaskRgb] & 0x00FFFFFFu;
    const std::uint32_t a_mask = ((~regs_[kMaskAlpha] & 0xFFu) << 24u);
    const std::uint32_t write_mask = rgb_mask | ((regs_[kStencilTestEnable] & 1u) != 0 ? 0u : a_mask);
    write_pixel(x, y, pack(c[0], c[1], c[2], c[3]), write_mask);
}

// ---------------------------------------------------------------- framebuffer

std::uint32_t Ge::read_pixel(int x, int y) const {
    const std::uint32_t fb = kVram | (regs_[kFramebufPtr] & 0x1FFFF0u);
    const std::uint32_t stride = regs_[kFramebufWidth] & 0x7FCu;
    const std::uint32_t format = regs_[kFramebufPixFormat] & 3u;
    const std::uint32_t index = static_cast<std::uint32_t>(y) * stride + static_cast<std::uint32_t>(x);
    if (format == 3) return rd32(fb + index * 4u);
    return decode16(rd16(fb + index * 2u), format);
}

void Ge::write_pixel(int x, int y, std::uint32_t abgr, std::uint32_t write_mask) {
    const std::uint32_t fb = kVram | (regs_[kFramebufPtr] & 0x1FFFF0u);
    const std::uint32_t stride = regs_[kFramebufWidth] & 0x7FCu;
    if (stride == 0 || static_cast<std::uint32_t>(x) >= stride) return;
    const std::uint32_t format = regs_[kFramebufPixFormat] & 3u;
    const std::uint32_t index = static_cast<std::uint32_t>(y) * stride + static_cast<std::uint32_t>(x);
    if (format == 3) {
        const std::uint32_t a = fb + index * 4u;
        const std::uint32_t old = write_mask == 0xFFFFFFFFu ? 0u : rd32(a);
        wr32(a, (abgr & write_mask) | (old & ~write_mask));
    } else {
        const std::uint32_t a = fb + index * 2u;
        std::uint32_t value = abgr;
        if (write_mask != 0xFFFFFFFFu) {
            const std::uint32_t old = decode16(rd16(a), format);
            value = (abgr & write_mask) | (old & ~write_mask);
        }
        wr16(a, static_cast<std::uint16_t>(encode16(value, format)));
    }
}

void Ge::block_transfer(std::uint32_t data) {
    ++stats_.transfers;
    const std::uint32_t bpp = (data & 1u) != 0 ? 4u : 2u;
    const std::uint32_t src = (regs_[kTransferSrc] & 0xFFFFF0u) | ((regs_[kTransferSrcW] & 0xFF0000u) << 8u);
    const std::uint32_t dst = (regs_[kTransferDst] & 0xFFFFF0u) | ((regs_[kTransferDstW] & 0xFF0000u) << 8u);
    const std::uint32_t src_stride = regs_[kTransferSrcW] & 0x7F8u;
    const std::uint32_t dst_stride = regs_[kTransferDstW] & 0x7F8u;
    const std::uint32_t sx = regs_[kTransferSrcPos] & 0x3FFu, sy = (regs_[kTransferSrcPos] >> 10u) & 0x3FFu;
    const std::uint32_t dx = regs_[kTransferDstPos] & 0x3FFu, dy = (regs_[kTransferDstPos] >> 10u) & 0x3FFu;
    const std::uint32_t w = (regs_[kTransferSize] & 0x3FFu) + 1u, h = ((regs_[kTransferSize] >> 10u) & 0x3FFu) + 1u;
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint8_t *from = host(src + ((sy + y) * src_stride + sx) * bpp, w * bpp);
        std::uint8_t *to = host(dst + ((dy + y) * dst_stride + dx) * bpp, w * bpp);
        if (from != nullptr && to != nullptr) std::memmove(to, from, w * bpp);
    }
    if (backend_ != nullptr) backend_->block_transfer(src, src_stride, sx, sy, dst, dst_stride, dx, dy, w, h, bpp);
}

// ---------------------------------------------------------------- textures

void Ge::load_clut(std::uint32_t data) {
    ++clut_generation_;
    const std::uint32_t address = (regs_[kClutAddr] & 0xFFFFF0u) | ((regs_[kClutAddrUpper] & 0x0F0000u) << 8u);
    const std::uint32_t bytes = std::min<std::uint32_t>((data & 0x3Fu) * 32u, 1024u);
    clut_last_bytes_ = bytes;
    clut_max_bytes_ = std::max(clut_max_bytes_, bytes);
    for (std::uint32_t i = 0; i < bytes / 4u; ++i) {
        clut_[i] = rd32(address + i * 4u);
    }
}

std::uint32_t Ge::clut_lookup(std::uint32_t index) const {
    const std::uint32_t cf = regs_[kClutFormat];
    const std::uint32_t format = cf & 3u;
    const std::uint32_t shift = (cf >> 2u) & 0x1Fu;
    const std::uint32_t mask = (cf >> 8u) & 0xFFu;
    const std::uint32_t start = ((cf >> 16u) & 0x1Fu) * 16u;
    const std::uint32_t i = (((index >> shift) & mask) | start) & 0x1FFu;
    if (format == 3) return clut_[i & 0xFFu];
    const std::uint32_t word = clut_[(i >> 1u) & 0xFFu];
    return decode16((i & 1u) != 0 ? word >> 16u : word & 0xFFFFu, format);
}

std::uint32_t Ge::fetch_texel(int level, int x, int y) const {
    const auto lv = static_cast<std::uint32_t>(level);
    const std::uint32_t addr = (regs_[kTexAddr0 + lv] & 0xFFFFF0u) | ((regs_[kTexBufWidth0 + lv] & 0x0F0000u) << 8u);
    const std::uint32_t stride = regs_[kTexBufWidth0 + lv] & 0x7FFu;
    const std::uint32_t format = regs_[kTexFormat] & 0xFu;
    const bool swizzled = (regs_[kTexMode] & 1u) != 0;
    const auto ux = static_cast<std::uint32_t>(x), uy = static_cast<std::uint32_t>(y);

    // DXT formats: 4x4 blocks, colors first then indices in PSP order.
    if (format >= 8 && format <= 10) {
        const std::uint32_t block_bytes = format == 8 ? 8u : 16u;
        const std::uint32_t blocks_per_row = std::max(1u, stride / 4u);
        const std::uint32_t block = addr + ((uy / 4u) * blocks_per_row + ux / 4u) * block_bytes;
        const std::uint32_t color_block = block + (format == 8 ? 0u : 8u);
        const std::uint32_t lines = rd32(color_block);
        const std::uint32_t c0 = rd16(color_block + 4), c1 = rd16(color_block + 6);
        const std::uint32_t sel = (lines >> (((uy & 3u) * 4u + (ux & 3u)) * 2u)) & 3u;
        float a[4], b[4];
        unpack(decode16(c0, 0), a);
        unpack(decode16(c1, 0), b);
        std::uint32_t out;
        if (sel == 0) out = pack(a[0], a[1], a[2], 255);
        else if (sel == 1) out = pack(b[0], b[1], b[2], 255);
        else if (c0 > c1 || format != 8) {
            const float t = sel == 2 ? 1.0f / 3.0f : 2.0f / 3.0f;
            out = pack(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t, 255);
        } else {
            out = sel == 2 ? pack((a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2, 255) : 0u;
        }
        if (format == 9) {
            const std::uint32_t alpha = (rd16(block + (uy & 3u) * 2u) >> ((ux & 3u) * 4u)) & 0xFu;
            out = (out & 0x00FFFFFFu) | (expand4(alpha) << 24u);
        } else if (format == 10) {
            const std::uint32_t a0 = rd8(block + 6), a1 = rd8(block + 7);
            const std::uint64_t bits = rd32(block) | (static_cast<std::uint64_t>(rd16(block + 4)) << 32u);
            const std::uint32_t code = static_cast<std::uint32_t>(bits >> (((uy & 3u) * 4u + (ux & 3u)) * 3u)) & 7u;
            std::uint32_t alpha;
            if (code == 0) alpha = a0;
            else if (code == 1) alpha = a1;
            else if (a0 > a1) alpha = ((8u - code) * a0 + (code - 1u) * a1) / 7u;
            else alpha = code == 6 ? 0u : code == 7 ? 255u : ((6u - code) * a0 + (code - 1u) * a1) / 5u;
            out = (out & 0x00FFFFFFu) | (alpha << 24u);
        }
        return out;
    }

    // Bits per texel.
    static constexpr std::uint32_t bits_for[8] = {16, 16, 16, 32, 4, 8, 16, 32};
    const std::uint32_t bits = bits_for[format & 7u];
    const std::uint32_t row_bytes = stride * bits / 8u;
    const std::uint32_t xbyte = ux * bits / 8u;
    std::uint32_t offset;
    if (swizzled) {
        const std::uint32_t blocks_per_row = std::max(1u, row_bytes / 16u);
        offset = ((uy / 8u) * blocks_per_row + xbyte / 16u) * 128u + (uy % 8u) * 16u + (xbyte % 16u);
    } else {
        offset = uy * row_bytes + xbyte;
    }
    const std::uint32_t a = addr + offset;
    switch (format) {
    case 0: case 1: case 2: return decode16(rd16(a), format);
    case 3: return rd32(a);
    case 4: return clut_lookup((rd8(a) >> ((ux & 1u) * 4u)) & 0xFu);
    case 5: return clut_lookup(rd8(a));
    case 6: return clut_lookup(rd16(a));
    default: return clut_lookup(rd32(a));
    }
}

void Ge::sample_texture(float u, float v, float out[4]) const {
    const std::uint32_t size = regs_[kTexSize0];
    const int w = 1 << (size & 0xFu), h = 1 << ((size >> 8u) & 0xFu);
    const bool clamp_u = (regs_[kTexWrap] & 1u) != 0, clamp_v = (regs_[kTexWrap] & 0x100u) != 0;
    auto wrap = [](int c, int n, bool clampit) {
        if (clampit) return std::clamp(c, 0, n - 1);
        return c & (n - 1);
    };
    const bool linear = (regs_[kTexFilter] & 0x100u) != 0; // magnification filter
    const float fx = u * static_cast<float>(w) - (linear ? 0.5f : 0.0f);
    const float fy = v * static_cast<float>(h) - (linear ? 0.5f : 0.0f);
    if (!linear) {
        unpack(fetch_texel(0, wrap(static_cast<int>(std::floor(fx)), w, clamp_u),
                           wrap(static_cast<int>(std::floor(fy)), h, clamp_v)), out);
        return;
    }
    const int x0 = static_cast<int>(std::floor(fx)), y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0), ty = fy - static_cast<float>(y0);
    float c00[4], c10[4], c01[4], c11[4];
    unpack(fetch_texel(0, wrap(x0, w, clamp_u), wrap(y0, h, clamp_v)), c00);
    unpack(fetch_texel(0, wrap(x0 + 1, w, clamp_u), wrap(y0, h, clamp_v)), c10);
    unpack(fetch_texel(0, wrap(x0, w, clamp_u), wrap(y0 + 1, h, clamp_v)), c01);
    unpack(fetch_texel(0, wrap(x0 + 1, w, clamp_u), wrap(y0 + 1, h, clamp_v)), c11);
    for (int i = 0; i < 4; ++i) {
        const float top = c00[i] + (c10[i] - c00[i]) * tx;
        const float bottom = c01[i] + (c11[i] - c01[i]) * tx;
        out[i] = top + (bottom - top) * ty;
    }
}

} // namespace mhf::psp::gpu

namespace mhf::psp::gpu {

// ---------------------------------------------------------------- texture access for backends

Ge::TextureInfo Ge::texture_info() const {
    TextureInfo t;
    t.address = (regs_[kTexAddr0] & 0xFFFFF0u) | ((regs_[kTexBufWidth0] & 0x0F0000u) << 8u);
    t.stride = regs_[kTexBufWidth0] & 0x7FFu;
    t.format = regs_[kTexFormat] & 0xFu;
    t.width = 1u << (regs_[kTexSize0] & 0xFu);
    t.height = 1u << ((regs_[kTexSize0] >> 8u) & 0xFu);
    t.swizzled = (regs_[kTexMode] & 1u) != 0;
    static constexpr std::uint32_t bits_for[11] = {16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8};
    const std::uint32_t bits = bits_for[std::min<std::uint32_t>(t.format, 10u)];
    const std::uint32_t rows = t.swizzled ? (t.height + 7u) & ~7u : t.height;
    t.bytes = std::max(t.stride, t.width) * rows * bits / 8u;
    return t;
}

void Ge::decode_texture(std::uint32_t *out) const {
    const TextureInfo t = texture_info();
    const auto plain = [&](std::uint32_t *to) {
        for (std::uint32_t y = 0; y < t.height; ++y) {
            for (std::uint32_t x = 0; x < t.width; ++x) {
                to[y * t.width + x] = fetch_texel(0, static_cast<int>(x), static_cast<int>(y));
            }
        }
    };
    if (!decode_texture_fast(t, out)) {
        plain(out);
        return;
    }
    // MHF_GE_CHECK=1: every texture again texel by texel, and whether it differs.
    static const bool check = std::getenv("MHF_GE_CHECK") != nullptr;
    if (check) {
        thread_local std::uint64_t textures = 0, differing = 0; // the drawing thread's
        std::vector<std::uint32_t> again(static_cast<std::size_t>(t.width) * t.height);
        plain(again.data());
        const bool same = std::equal(again.begin(), again.end(), out);
        if (!same && differing < 20) {
            std::fprintf(stderr, "[ge] check: texture %08X format %u %ux%u stride %u swizzled %d differs\n", t.address, t.format,
                         t.width, t.height, t.stride, t.swizzled ? 1 : 0);
        }
        differing += same ? 0u : 1u;
        if ((++textures & 1023u) == 0) {
            std::fprintf(stderr, "[ge] check: %llu textures decoded fast, %llu differing\n",
                         static_cast<unsigned long long>(textures), static_cast<unsigned long long>(differing));
        }
    }
}

std::uint64_t Ge::palette_hash() const {
    const std::uint32_t format = regs_[kTexFormat] & 0xFu;
    if (format != 4u && format != 5u) return 0;
    if (palette_hash_[0] != 0 && palette_hash_[1] == clut_generation_ && palette_hash_[2] == regs_[kClutFormat] && palette_hash_[3] == format) {
        return palette_hash_[0];
    }
    std::uint64_t h = 0xCBF29CE484222325ull;
    const std::uint32_t count = format == 4u ? 16u : 256u;
    for (std::uint32_t i = 0; i < count; ++i) h = (h ^ clut_lookup(i)) * 0x100000001B3ull;
    palette_hash_ = {h | 1u, clut_generation_, regs_[kClutFormat], format};
    return palette_hash_[0];
}

// The same texels as fetch_texel gives, the texture's settings read once and the memory read straight: for the
// formats that are not compressed, when the whole texture is in memory and its rows are no wider than its stride.
bool Ge::decode_texture_fast(const TextureInfo &t, std::uint32_t *out) const {
    if (t.format > 7 || t.width > t.stride) return false;
    const std::uint8_t *base = host(t.address, t.bytes);
    if (base == nullptr) return false;
    static constexpr std::uint32_t bits_for[8] = {16, 16, 16, 32, 4, 8, 16, 32};
    const std::uint32_t bits = bits_for[t.format];
    const std::uint32_t row_bytes = t.stride * bits / 8u;
    const std::uint32_t blocks_per_row = row_bytes / 16u;
    if (t.swizzled && blocks_per_row == 0) return false;
    std::array<std::uint32_t, 256> palette{};
    if (t.format == 4 || t.format == 5) {
        for (std::uint32_t i = 0; i < (t.format == 4 ? 16u : 256u); ++i) palette[i] = clut_lookup(i);
    }
    const auto each = [&](const auto &texel) {
        for (std::uint32_t y = 0; y < t.height; ++y) {
            std::uint32_t *row = out + static_cast<std::size_t>(y) * t.width;
            for (std::uint32_t x = 0; x < t.width; ++x) {
                const std::uint32_t xbyte = x * bits / 8u;
                const std::uint32_t offset =
                    t.swizzled ? ((y / 8u) * blocks_per_row + xbyte / 16u) * 128u + (y % 8u) * 16u + (xbyte % 16u)
                               : y * row_bytes + xbyte;
                row[x] = texel(base + offset, x);
            }
        }
    };
    const auto load16 = [](const std::uint8_t *p) {
        std::uint16_t v;
        std::memcpy(&v, p, 2);
        return static_cast<std::uint32_t>(v);
    };
    const auto load32 = [](const std::uint8_t *p) {
        std::uint32_t v;
        std::memcpy(&v, p, 4);
        return v;
    };
    switch (t.format) {
    case 0: case 1: case 2: {
        const std::uint32_t format = t.format;
        each([&](const std::uint8_t *p, std::uint32_t) { return decode16(load16(p), format); });
        break;
    }
    case 3: each([&](const std::uint8_t *p, std::uint32_t) { return load32(p); }); break;
    case 4: each([&](const std::uint8_t *p, std::uint32_t x) { return palette[(*p >> ((x & 1u) * 4u)) & 0xFu]; }); break;
    case 5: each([&](const std::uint8_t *p, std::uint32_t) { return palette[*p]; }); break;
    case 6: each([&](const std::uint8_t *p, std::uint32_t) { return clut_lookup(load16(p)); }); break;
    default: each([&](const std::uint8_t *p, std::uint32_t) { return clut_lookup(load32(p)); }); break;
    }
    return true;
}

std::uint64_t Ge::texel_checksum() const {
    const TextureInfo t = texture_info();
    // Four independent lanes, so that the multiplications overlap instead of each waiting for the one before.
    constexpr std::uint64_t kPrime = 0x100000001B3ull;
    std::uint64_t lane[4] = {0xCBF29CE484222325ull, 0x84222325CBF29CE4ull, 0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full};
    lane[0] = (lane[0] ^ t.address) * kPrime;
    lane[1] = (lane[1] ^ ((static_cast<std::uint64_t>(t.format) << 32u) | (t.width << 16u) | t.height)) * kPrime;
    lane[2] = (lane[2] ^ (t.stride | (t.swizzled ? 0x10000u : 0u))) * kPrime;
    if (const std::uint8_t *p = host(t.address, t.bytes)) {
        std::uint32_t i = 0;
        for (; i + 32u <= t.bytes; i += 32u) {
            std::uint64_t v[4];
            std::memcpy(v, p + i, 32);
            for (int k = 0; k < 4; ++k) lane[k] = (lane[k] ^ v[k]) * kPrime;
        }
        for (; i < t.bytes; ++i) lane[3] = (lane[3] ^ p[i]) * kPrime;
    }
    std::uint64_t h = lane[0];
    for (int k = 1; k < 4; ++k) h = (h ^ (lane[k] >> 29u) ^ lane[k]) * 0xBF58476D1CE4E5B9ull;
    return h ^ (h >> 31u);
}

std::uint64_t Ge::texture_hash(std::uint64_t *texels) const {
    const TextureInfo t = texture_info();
    // FNV-1a over 64-bit words: fast and good enough to tell textures apart.
    std::uint64_t h = 0xCBF29CE484222325ull;
    auto mix = [&h](std::uint64_t v) {
        h ^= v;
        h *= 0x100000001B3ull;
    };
    mix(t.address);
    mix((static_cast<std::uint64_t>(t.format) << 32u) | (t.width << 16u) | t.height);
    mix(t.stride | (t.swizzled ? 0x10000u : 0u));
    if (const std::uint8_t *p = host(t.address, t.bytes)) {
        std::uint32_t i = 0;
        for (; i + 8u <= t.bytes; i += 8u) {
            std::uint64_t v;
            std::memcpy(&v, p + i, 8);
            mix(v);
        }
        for (; i < t.bytes; ++i) mix(p[i]);
    }
    if (texels != nullptr) *texels = h;
    if (t.format >= 4u && t.format <= 7u) {
        mix(regs_[kClutFormat]);
        for (const std::uint32_t c : clut_) mix(c);
    }
    return h;
}

} // namespace mhf::psp::gpu
