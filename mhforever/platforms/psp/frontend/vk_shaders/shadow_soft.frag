#version 450
#extension GL_GOOGLE_include_directive : require
// What darkens the picture, at the factor's size: the factor with its small blur, times what the ambient occlusion leaves
// (s.ints.w: the picture's pixels per pixel of it; 0: none), both lifted under see-through effects (r), with the distance from the
// eye (g, b), by which shadow_apply.frag brings it up to full size. Worked out there, for four times the pixels, it took most of
// that pass.
#include "shadow.glsl"
#include "ao.glsl"
layout(set = 2, binding = 0) uniform sampler2D u_factor;
layout(set = 3, binding = 0) uniform sampler2D u_mask; // how much see-through effects that keep no depth cover each pixel
layout(set = 4, binding = 0) uniform sampler2D u_ao;
layout(location = 0) out vec4 o_color;
// What the occlusion leaves of the picture. Where no pixel of it is on the surface here (something thinner than them, as the
// rails of a fence): from all of them.
float open_to_the_sky(ivec2 full, float here) {
    vec2 size = vec2(textureSize(u_ao, 0)), at = vec2(full) / float(s.ints.w), low = floor(at), f = at - low, uv = (low + 1.0) / size;
    vec4 open = textureGather(u_ao, uv, 0);
    float least = min(min(open.x, open.y), min(open.z, open.w)), most = max(max(open.x, open.y), max(open.z, open.w));
    float total = open.x, weight = 1.0;
    if (most - least > 2.5 / 255.0) {
        vec4 g = textureGather(u_ao, uv, 1), b = textureGather(u_ao, uv, 2), v = (floor(g * 255.0 + 0.5) * 256.0 + floor(b * 255.0 + 0.5)) / 65535.0;
        vec4 there = v * v * kAoFar;
        vec4 w = vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y)) *
                 (exp(-min(abs(there - here) / (0.02 * here + 2.0), 30.0)) + 0.02);
        weight = dot(w, vec4(1.0));
        total = dot(open, w);
    } else if (least == 1.0) return 1.0;
    // Towards a darkest shade, not straight into black.
    const float kDarkest = 0.6;
    return 1.0 - kDarkest * (1.0 - exp(-s.fog.w * (1.0 - total / weight) / kDarkest));
}
void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy), size = textureSize(u_factor, 0) - ivec2(1);
    vec4 own = texelFetch(u_factor, ip, 0); // its g and b: the distance from the eye
    if (own.g == 1.0) { // the sky
        o_color = vec4(1.0, own.gb, 1.0);
        return;
    }
    // Blurred only with pixels on about the same surface, by distance from the eye: by the depth as it is kept, the branches of
    // a tree far away were the same as what stands behind them, and took its shade or not from picture to picture.
    float here = unpack_distance(own.gb), near = 250.0 / max(here, 1.0), all = 1.0;
    vec2 sum = own.ra;
    for (int i = 0; i < 9; ++i) {
        if (i == 4) continue;
        vec4 c = texelFetch(u_factor, clamp(ip + (ivec2(i % 3, i / 3) - 1) * s.ints.y, ivec2(0), size), 0);
        float w = exp(-0.5 * min(abs(unpack_distance(c.gb) - here) * near, 30.0));
        sum += c.ra * w;
        all += w;
    }
    sum /= all;
    float shade = mix(own.r, sum.x, clamp(sum.y * 4.0, 0.0, 1.0));
    // Before the effects' mask: the occlusion is the ground's as the shadow is, and hung as a dark streak in the dust before it.
    if (s.ints.w != 0) shade *= open_to_the_sky(ip * s.ints.x, here);
    vec4 m = s.ints.z != 0 && shade < 1.0 ? texelFetch(u_mask, ip * s.ints.x / s.ints.z, 0) : vec4(0.0);
    if (m.r + m.g > 0.0) {
        float behind = here - abs(eye_z(m.a)), covered = m.r * clamp((behind - 20.0) / 30.0, 0.0, 1.0);
        if (behind > -2.0) covered = 1.0 - (1.0 - covered) * (1.0 - m.g);
        shade = mix(shade, 1.0, covered);
    }
    o_color = vec4(shade, own.gb, 1.0);
}
