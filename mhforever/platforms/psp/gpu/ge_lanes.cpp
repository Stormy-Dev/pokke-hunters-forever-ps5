// Transform and lighting for many vertices at once (docs/05-runtime-hle.md §6): what Ge::transform, Ge::light and
// Ge::to_screen do for one vertex, worked out side by side for as many as the processor's vectors hold.
//
// The same operations in the same order as there (the build does not let the compiler contract them), so every bit is the
// same: MHF_GE_CHECK=1 compares each vertex with the plain way. A change to one of the two belongs in the other as well.

#include "ge.hpp"

#include <algorithm>
#include <cmath>

namespace mhf::psp::gpu {

#if defined(__clang__) || defined(__GNUC__)

namespace {

#if defined(__AVX__)
constexpr unsigned kLanes = 8;
#else
constexpr unsigned kLanes = 4;
#endif
typedef float F __attribute__((vector_size(kLanes * 4u)));
typedef std::int32_t I __attribute__((vector_size(kLanes * 4u)));
#define MHF_LANES_INLINE static inline __attribute__((always_inline))

MHF_LANES_INLINE F all(float v) { return F{} + v; }
MHF_LANES_INLINE F root(F v) {
#if defined(__clang__) && __has_builtin(__builtin_elementwise_sqrt)
    return __builtin_elementwise_sqrt(v);
#else
    for (unsigned l = 0; l < kLanes; ++l) v[l] = std::sqrt(v[l]);
    return v;
#endif
}
MHF_LANES_INLINE F power(F base, float exponent) {
    for (unsigned l = 0; l < kLanes; ++l) base[l] = std::pow(base[l], exponent);
    return base;
}
// std::min and std::max, the choice between equal or unordered values included.
MHF_LANES_INLINE F least(F a, F b) { return b < a ? b : a; }
MHF_LANES_INLINE F most(F a, F b) { return a < b ? b : a; }
MHF_LANES_INLINE F between(F v, F low, F high) { return v < low ? low : (high < v ? high : v); }
MHF_LANES_INLINE I byte_of(F v) { return __builtin_convertvector(between(v, all(0.0f), all(255.0f)) + 0.5f, I); }
MHF_LANES_INLINE void mul43(const float *m, const F *in, F *out) {
    for (unsigned i = 0; i < 3; ++i) out[i] = in[0] * m[i] + in[1] * m[3 + i] + in[2] * m[6 + i] + m[9 + i];
}
MHF_LANES_INLINE void mul43_direction(const float *m, const F *in, F *out) {
    for (unsigned i = 0; i < 3; ++i) out[i] = in[0] * m[i] + in[1] * m[3 + i] + in[2] * m[6 + i] + 0.0f * m[9 + i];
}

} // namespace

void Ge::transform_lanes(const DecodedVertex *in, const std::uint32_t *sources, unsigned n, Vertex *out, ScreenPoint *points) const {
    const TransformSetup &s = transform_setup_;
    const LightSetup &ls = light_setup_;
    const float xs = float24(regs_[0x42]), ys = float24(regs_[0x43]), zs = float24(regs_[0x44]);
    const float xc = float24(regs_[0x45]), yc = float24(regs_[0x46]), zc = float24(regs_[0x47]);
    const float offset_x = static_cast<float>(regs_[0x4C] & 0xFFFFu) / 16.0f, offset_y = static_cast<float>(regs_[0x4D] & 0xFFFFu) / 16.0f;
    for (unsigned at = 0; at < n; at += kLanes) {
        const unsigned used = std::min(kLanes, n - at);
        // The vertices' parts side by side (the last one again in the lanes left over).
        const DecodedVertex *v[kLanes];
        for (unsigned l = 0; l < kLanes; ++l) v[l] = in + at + std::min(l, used - 1u);
        const auto gather = [&](const auto &part) {
            F r;
            for (unsigned l = 0; l < kLanes; ++l) r[l] = part(*v[l]);
            return r;
        };
        F model[3], normal[3]{}, uv[2], colour[4]{};
        for (unsigned c = 0; c < 3; ++c) model[c] = gather([c](const DecodedVertex &d) { return d.pos[c]; });
        for (unsigned c = 0; c < 2; ++c) uv[c] = gather([c](const DecodedVertex &d) { return d.uv[c]; });
        if (s.lighting || s.texgen)
            for (unsigned c = 0; c < 3; ++c) normal[c] = gather([c](const DecodedVertex &d) { return d.normal[c]; });
        const bool has_colour = in[at].has_color; // one vertex type: all of them or none
        if (has_colour)
            for (unsigned c = 0; c < 4; ++c) colour[c] = gather([c](const DecodedVertex &d) { return d.color[c]; });
        const F read_normal[3] = {normal[0], normal[1], normal[2]};
        if (s.skinned) {
            F p[3]{}, nn[3]{};
            for (unsigned b = 0; b < s.bones; ++b) {
                const F weight = gather([b](const DecodedVertex &d) { return d.weights[b]; });
                F t[3];
                mul43(bones_[b].m.data(), model, t);
                for (unsigned c = 0; c < 3; ++c) p[c] += t[c] * weight;
                if (!s.lighting) continue;
                mul43_direction(bones_[b].m.data(), read_normal, t);
                for (unsigned c = 0; c < 3; ++c) nn[c] += t[c] * weight;
            }
            for (unsigned c = 0; c < 3; ++c) {
                model[c] = p[c];
                normal[c] = nn[c];
            }
        }
        F world[3], view[3], clip[4];
        mul43(world_.m.data(), model, world);
        mul43(view_.m.data(), world, view);
        for (unsigned i = 0; i < 4; ++i)
            clip[i] = view[0] * proj_.m[i] + view[1] * proj_.m[4 + i] + view[2] * proj_.m[8 + i] + proj_.m[12 + i];

        // Texture coordinates.
        F u, t;
        if (s.texgen) {
            F src[3] = {model[0], model[1], model[2]};
            if (s.texgen_source == 1) {
                src[0] = uv[0];
                src[1] = uv[1];
                src[2] = F{};
            }
            if (s.texgen_source >= 2)
                for (unsigned c = 0; c < 3; ++c) src[c] = read_normal[c];
            F q[3];
            mul43(texgen_.m.data(), src, q);
            u = q[2] != 0.0f ? q[0] / q[2] : q[0];
            t = q[2] != 0.0f ? q[1] / q[2] : q[1];
        } else {
            u = uv[0] * s.scale_u + s.offset_u;
            t = uv[1] * s.scale_v + s.offset_v;
        }

        // Colour.
        F rgba[4], specular_out[3]{};
        if (s.lighting) {
            const std::uint32_t update = has_colour ? ls.update : 0u;
            F ambient[4], diffuse[3], specular[3];
            for (unsigned c = 0; c < 4; ++c) ambient[c] = (update & 1u) != 0 ? colour[c] : all(ls.ambient[c]);
            for (unsigned c = 0; c < 3; ++c) {
                diffuse[c] = (update & 2u) != 0 ? colour[c] : all(ls.diffuse[c]);
                specular[c] = (update & 4u) != 0 ? colour[c] : all(ls.specular[c]);
                rgba[c] = ls.emissive[c] + ls.global[c] * ambient[c] / 255.0f;
            }
            rgba[3] = ls.global[3] * ambient[3] / 255.0f;
            F wn[3];
            mul43_direction(world_.m.data(), normal, wn);
            const F nl = root(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
            for (F &c : wn) c = nl > 0.0f ? c / nl : c;
            if (ls.reverse_normal)
                for (F &c : wn) c = -c;
            for (const LightSetup::Light &l : ls.lights) {
                if (!l.on) continue;
                F L[3], attenuation = all(1.0f);
                if (l.kind == 0) {
                    for (unsigned c = 0; c < 3; ++c) L[c] = all(l.direction[c]);
                } else {
                    for (unsigned c = 0; c < 3; ++c) L[c] = l.lp[c] - world[c];
                    const F d = root(L[0] * L[0] + L[1] * L[1] + L[2] * L[2]);
                    const F denom = l.att[0] + l.att[1] * d + l.att[2] * d * d;
                    attenuation = denom > 0.0f ? least(all(1.0f), 1.0f / denom) : all(1.0f);
                    for (F &c : L) c = d > 0.0f ? c / d : c;
                }
                if (l.kind == 2) {
                    const float *ld = l.ld;
                    const float dl = std::sqrt(ld[0] * ld[0] + ld[1] * ld[1] + ld[2] * ld[2]);
                    F spot = dl > 0 ? -(L[0] * ld[0] + L[1] * ld[1] + L[2] * ld[2]) / dl : F{};
                    spot = spot >= l.cutoff ? power(most(spot, F{}), l.spot_exp) : F{};
                    attenuation *= spot;
                }
                F dot = most(F{}, wn[0] * L[0] + wn[1] * L[1] + wn[2] * L[2]);
                if (l.comp == 2) dot = power(dot, ls.shininess);
                for (unsigned c = 0; c < 3; ++c)
                    rgba[c] += attenuation * (l.lac[c] * ambient[c] + l.ldc[c] * diffuse[c] * dot) / 255.0f;
                if (l.comp == 1) {
                    const F h[3] = {L[0], L[1], L[2] + 1.0f};
                    const F hl = root(h[0] * h[0] + h[1] * h[1] + h[2] * h[2]);
                    const F sp = hl > 0.0f ? power(most(F{}, (wn[0] * h[0] + wn[1] * h[1] + wn[2] * h[2]) / hl), ls.shininess) : F{};
                    for (unsigned c = 0; c < 3; ++c)
                        specular_out[c] = dot > 0.0f ? specular_out[c] + attenuation * l.lsc[c] * specular[c] * sp / 255.0f : specular_out[c];
                }
            }
            if (!ls.separate) {
                for (unsigned c = 0; c < 3; ++c) {
                    rgba[c] += specular_out[c];
                    specular_out[c] = F{};
                }
            }
            for (F &c : rgba) c = least(c, all(255.0f));
            for (F &c : specular_out) c = least(c, all(255.0f));
        } else {
            for (unsigned c = 0; c < 4; ++c) rgba[c] = has_colour ? colour[c] : all(s.material[c]);
        }
        const F fog = s.fog ? between((view[2] + s.fog_end) * s.fog_slope, all(0.0f), all(1.0f)) : all(1.0f);

        for (unsigned l = 0; l < used; ++l) {
            Vertex &o = out[at + l];
            o.x = clip[0][l];
            o.y = clip[1][l];
            o.z = clip[2][l];
            o.w = clip[3][l];
            o.u = u[l];
            o.v = t[l];
            o.r = rgba[0][l];
            o.g = rgba[1][l];
            o.b = rgba[2][l];
            o.a = rgba[3][l];
            o.sr = specular_out[0][l];
            o.sg = specular_out[1][l];
            o.sb = specular_out[2][l];
            o.fog = fog[l];
            for (unsigned c = 0; c < 3; ++c) o.world[c] = world[c][l];
            o.has_world = true;
            o.source = sources[at + l];
        }
        if (points == nullptr) continue;
        // On the screen (to_screen), where that leaves it (draw_triangle), and the colours in bytes.
        const F inv_w = clip[3] != 0.0f ? 1.0f / clip[3] : all(1.0f);
        const F x = clip[0] * inv_w * xs + xc - offset_x, y = clip[1] * inv_w * ys + yc - offset_y, z = clip[2] * inv_w * zs + zc;
        const F sx = x + offset_x, sy = y + offset_y;
        const I front = (clip[2] > -clip[3]) & (clip[3] > 0.0f);
        const I held = (sx >= guard_band_.low) & (sx < guard_band_.high) & (sy >= guard_band_.low) & (sy < guard_band_.high);
        const I primary = byte_of(rgba[0]) | (byte_of(rgba[1]) << 8) | (byte_of(rgba[2]) << 16) | (byte_of(rgba[3]) << 24);
        const I secondary = byte_of(specular_out[0]) | (byte_of(specular_out[1]) << 8) | (byte_of(specular_out[2]) << 16);
        for (unsigned l = 0; l < used; ++l) {
            ScreenPoint &p = points[at + l];
            p.x = x[l];
            p.y = y[l];
            p.z = z[l];
            p.inv_w = inv_w[l];
            p.color = static_cast<std::uint32_t>(primary[l]);
            p.specular = static_cast<std::uint32_t>(secondary[l]);
            p.place = front[l] == 0 ? ScreenPoint::Behind : held[l] == 0 ? ScreenPoint::Outside : ScreenPoint::Held;
        }
    }
}

#else // a compiler without vector types: one at a time

void Ge::transform_lanes(const DecodedVertex *in, const std::uint32_t *sources, unsigned n, Vertex *out, ScreenPoint *points) const {
    for (unsigned k = 0; k < n; ++k) {
        out[k] = transform(in[k]);
        out[k].source = sources[k];
        if (points != nullptr) points[k] = screen_point(out[k]);
    }
}

#endif

} // namespace mhf::psp::gpu
