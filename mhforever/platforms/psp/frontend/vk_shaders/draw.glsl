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
#ifdef SOFT
// A particle is a flat sheet that faces the camera: where it goes into the ground, the depth test cut it off in a straight line. Here it
// fades away over the last bit before what stands behind it, and the depth, which this pass only reads, is tested along with it. The
// distance from the eye is `env.w` / (depth - `fog_color.w`); how much of it the fading takes: 1 / `alpha.w`, as a float's bits.
layout(set = 1, binding = 0) uniform sampler2D u_depth;
float soft() {
    float inverse = (texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r * 65535.0 - p.fog_color.w) / p.env.w;
    if (inverse <= 0.0) return 1.0; // nothing stands there
    float t = clamp((1.0 / inverse - 1.0 / gl_FragCoord.w) * intBitsToFloat(p.alpha.w), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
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
    o_color = clamp(c, 0.0, 1.0);
    if (kState == 0 && p.alpha.z != 0) { // how much it covers, and how near it is; its clear parts cover nothing
        float covers = p.alpha.z == 2 ? max(max(o_color.r, o_color.g), o_color.b) * o_color.a : o_color.a;
        if (covers < 0.004) discard;
        o_color = vec4(covers, covers, 0.0, gl_FragCoord.z); // r or g, by the colour mask
    }
}
