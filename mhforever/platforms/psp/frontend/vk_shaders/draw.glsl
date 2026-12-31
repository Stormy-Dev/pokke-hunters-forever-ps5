// What draw.frag and draw_soft.frag share: the GE's texture function, fog, alpha test and depth range (vk_backend.cpp). Matches kDrawFragment (gl_shaders.hpp).
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 2) in vec3 v_spec;
layout(location = 3) in float v_fog;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(push_constant) uniform Draw {
    vec4 uv_xform;
    vec2 target;
    vec2 zrange;
    vec4 env;
    vec4 fog_color;
    ivec4 tex;
    ivec4 misc;
    ivec4 alpha; // reference, mask; how much this covers for the shadows' mask of see-through effects (0: drawn as it is,
                 // 1: by its alpha, 2: by the light it adds)
} p;
layout(location = 0) out vec4 o_color;
bool compare(int f, int a, int b) {
    if (f == 0) return false;
    if (f == 1) return true;
    if (f == 2) return a == b;
    if (f == 3) return a != b;
    if (f == 4) return a < b;
    if (f == 5) return a <= b;
    if (f == 6) return a > b;
    return a >= b;
}
// What this shader is made for (DrawConstants' state as bits, shader_state in vk_backend.cpp): 0 anything. Bit 0: nothing is
// ever discarded, so that the GPU can leave out hidden pixels before they are shaded. Bit 1: the bits after it hold the rest too.
layout(constant_id = 0) const int kState = 0;
const bool kKeeps = (kState & 1) != 0, kKnown = (kState & 2) != 0;
#if defined(SOFT) || defined(COVER) || defined(MASK)
// A particle is a flat sheet that faces the camera: where it goes into the ground, the depth test cut it off in a straight line. Here it
// fades away over the last bit before what stands behind it, and the depth, which this pass only reads, is tested along with it. The
// distance from the eye is `env.w` / (depth - `fog_color.w`); how much of it the fading takes at most: 1 / `alpha.w`, as a float's bits.
layout(set = 1, binding = 0) uniform sampler2D u_depth;
float eye_distance(ivec2 at) { // 0: nothing stands there
    float inverse = (texelFetch(u_depth, at, 0).r * 65535.0 - p.fog_color.w) / p.env.w;
    return inverse > 0.0 ? 1.0 / inverse : 0.0;
}
// How far a sheet is before what stands at `at`, in lengths of its fading. A big cloud close to a monster was all but gone when it faded
// over its own size, so it does over 20 units; but on the ground, which runs away from the eye, those are a few rows of the picture:
// there over as many as a thirtieth of its height takes.
float before(ivec2 at, float there) {
    float gap = there - 1.0 / gl_FragCoord.w, most = 1.0 / intBitsToFloat(p.alpha.w);
    if (most <= 20.0 || gap >= most) return gap / most;
    ivec2 size = textureSize(u_depth, 0), last = size - ivec2(1);
    int by = max(size.y / 272, 1);
    vec2 a = vec2(eye_distance(min(at + ivec2(by, 0), last)), eye_distance(min(at + ivec2(0, by), last)));
    vec2 b = vec2(eye_distance(max(at - ivec2(by, 0), ivec2(0))), eye_distance(max(at - ivec2(0, by), ivec2(0))));
    vec2 slope = min(abs(a - there), abs(b - there)) / float(by); // the smaller: not over the edge of a thing
    return gap / clamp(length(slope) * float(size.y) / 30.0, 20.0, most);
}
#endif
#if defined(SOFT) || defined(COVER)
float soft() {
    ivec2 at = ivec2(gl_FragCoord.xy);
    float there = eye_distance(at);
    return there == 0.0 ? 1.0 : smoothstep(0.0, 1.0, before(at, there));
}
#endif
#ifdef MASK
// `alpha.z` from bit 8 on: the picture's pixels per pixel of the mask, each way. A sheet well behind what stands there (over twice the
// fading's length) is hidden by a thing and not cut off by the ground: it covers all the same, as the pictures in between show it beside
// that thing (VulkanBackend::mask_pipeline).
float cut_off() {
    ivec2 at = ivec2(gl_FragCoord.xy) * (p.alpha.z >> 8);
    float there = eye_distance(at);
    if (there == 0.0) return 1.0;
    float t = before(at, there);
    return t >= 0.0 ? smoothstep(0.0, 1.0, t) : smoothstep(2.0, 4.0, -t);
}
#endif
void main() {
    bool clear = kKnown ? (kState & 4) != 0 : p.misc.x != 0, fog = kKnown ? (kState & 8) != 0 : p.misc.y != 0;
    bool ranged = kKnown ? (kState & 16) != 0 : p.misc.z != 0, textured = kKnown ? (kState & 32) != 0 : p.tex.x != 0;
    bool rgba = kKnown ? (kState & 64) != 0 : p.tex.z != 0, doubled = kKnown ? (kState & 128) != 0 : p.tex.w != 0;
    int func = kKnown ? kState >> 8 & 7 : p.tex.y, test = kKnown ? kState >> 11 & 7 : p.misc.w;
    vec4 c = v_color;
    if (!clear) {
        if (textured) {
            vec4 t = texture(u_tex, v_uv);
            if (func == 0) { c.rgb *= t.rgb; if (rgba) c.a *= t.a; }
            else if (func == 1) { c.rgb = rgba ? mix(c.rgb, t.rgb, t.a) : t.rgb; }
            else if (func == 2) { c.rgb = mix(c.rgb, p.env.rgb, t.rgb); if (rgba) c.a *= t.a; }
            else if (func == 3) { c.rgb = t.rgb; if (rgba) c.a = t.a; }
            else { c.rgb += t.rgb; if (rgba) c.a *= t.a; }
            if (doubled) c.rgb *= 2.0;
        }
        c.rgb = min(c.rgb + v_spec, vec3(1.0));
        if (fog) c.rgb = mix(p.fog_color.rgb, c.rgb, clamp(v_fog, 0.0, 1.0));
        if (!kKeeps && test != 1) {
            int a = int(clamp(c.a, 0.0, 1.0) * 255.0 + 0.5) & p.alpha.y;
            if (!compare(test, a, p.alpha.x & p.alpha.y)) discard;
        }
        if (!kKeeps && ranged) {
            float z = gl_FragCoord.z * 65535.0;
            if (z < p.zrange.x || z > p.zrange.y + 0.5) discard;
        }
    }
#ifdef SOFT
    c.a *= soft();
    if (c.a <= 0.0) discard;
#endif
#ifdef COVER
    c = clamp(c, 0.0, 1.0);
    // `alpha.z` (cover_later): what it does in bits 0 to 2, its depth test in 4 to 6, whether it is a soft particle in 7, its fixed
    // strength in 8 to 15 or, with bit 16, its alpha; how much it glows at most in 17 to 24. The scene is drawn: its depth is read.
    int does = p.alpha.z & 7, test_z = p.alpha.z >> 4 & 7;
    if ((p.alpha.z & 128) != 0) {
        c.a *= soft();
    } else if (test_z != 1) {
        float there = texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r, off = (gl_FragCoord.z - there) * 65535.0;
        if (test_z == 0 || (test_z >= 6 && off < -0.75) || ((test_z == 4 || test_z == 5) && off > 0.75) || (test_z == 2 && abs(off) > 0.75)) discard;
    }
    float light = max(max(c.r, c.g), c.b) * ((p.alpha.z & 65536) != 0 ? c.a : float(p.alpha.z >> 8 & 255) / 255.0);
    if (does == 5) { // light: over what glows behind it, towards the most an effect may; a faint shimmer hardly at all
        float share = smoothstep(0.1, 0.8, light);
        if (share < 0.002) discard;
        o_color = vec4(vec3(share * float(p.alpha.z >> 17 & 255) / 255.0), share);
        return;
    }
    // How much it hides of what glows behind it: all of it, a fixed share, by the light it adds or by its alpha.
    float hides = does == 3 ? 1.0 : does == 4 ? intBitsToFloat(p.alpha.w) : does == 2 ? light : c.a;
    if (hides < 0.002) discard;
    o_color = vec4(hides);
#else
    o_color = clamp(c, 0.0, 1.0);
    if (kState == 0 && p.alpha.z != 0) { // how much it covers, and how near it is; its clear parts cover nothing
        float covers = (p.alpha.z & 3) == 2 ? max(max(o_color.r, o_color.g), o_color.b) * o_color.a : o_color.a;
#ifdef MASK
        if ((p.alpha.z & 128) != 0) covers *= cut_off();
#endif
        if (covers < 0.004) discard;
        o_color = vec4(covers, covers, 0.0, gl_FragCoord.z); // r or g, by the colour mask
    }
#endif
}
