#version 450
#extension GL_GOOGLE_include_directive : require
// Ambient occlusion from the scene's depth (an enhancement; the PSP has none): how much the surfaces around a pixel close
// in on it, at half the shadows' factor's resolution each way (s.ints.x: target pixels per pixel of it). ao_blur.frag takes
// the pattern of the samples out again, ao_apply.frag brings it to full size and multiplies it into the picture.
// Strength s.fog.w (0: off; used by ao_apply.frag), radius s.rc1.w in the game's units. Out: how open it is (1: all, before
// the strength, so that nothing is cut off before it is averaged), and the distance from the eye (g, b).
#include "shadow.glsl"
#include "ao.glsl"
#include "shadow_kept.glsl"
layout(set = 1, binding = 0) uniform sampler2D u_depth; // ao_depth.frag's: its pixel k is the target's k * s.ints.x
layout(set = 2, binding = 0) uniform sampler2D u_kept; // s.ints.w 3: the flip's occlusion, averaged
layout(location = 0) out vec4 o_color;
// The eye-space point drawn at a pixel of it (as shadow_factor.frag works it out); w < 0: the sky.
vec4 eye_at(ivec2 k) {
    float d = texelFetch(u_depth, k, 0).r;
    ivec2 ip = k * s.ints.x;
    float ze = eye_z(d);
    float w = s.proj.w * ze + s.proj_z_vz.y;
    vec2 ndc = ((vec2(ip) + 0.5) / s.dir.w - s.vp.zw) / s.vp.xy;
    return vec4(ndc.x * w / s.proj.x, ndc.y * w / s.proj.y, ze, d >= 0.99995 ? -1.0 : 1.0);
}
void main() {
    o_color = vec4(1.0);
    float radius = s.rc1.w;
    if (s.fog.w <= 0.0) return;
    int down = s.ints.x;
    // Only what the picture shows: the target goes on below it, with other things in a flip's than in an in-between
    // picture's (the ground along the bottom edge flickered, dark in one and not in the other).
    ivec2 last = min((ivec2(min(s.size.zw, 2.0 * s.vp.zw) * s.dir.w + 0.5) - 1) / down, textureSize(u_depth, 0) - 1);
    ivec2 ip = min(ivec2(gl_FragCoord.xy), last);
    vec4 here = eye_at(ip);
    if (here.w < 0.0) return;
    vec3 p = here.xyz;
    o_color.gb = pack_distance(abs(p.z));
    if (s.ints.w == 3) {
        vec3 x = p - s.t.xyz;
        vec2 kept;
        if (kept_at(u_kept, vec3(dot(s.rc0.xyz, x), dot(s.rc1.xyz, x), dot(s.rc2.xyz, x)), down, kept)) {
            o_color.r = kept.x;
            return;
        }
    }
    // The surface's normal from the neighbours on the same side of an edge (the nearer in depth, each way).
    // Two of its pixels away: nearer, the steps of the depth turn it this way and that on flat ground.
    const int two = 2;
    vec3 r = eye_at(min(ip + ivec2(two, 0), last)).xyz, l = eye_at(max(ip - ivec2(two, 0), ivec2(0))).xyz;
    vec3 u = eye_at(min(ip + ivec2(0, two), last)).xyz, b = eye_at(max(ip - ivec2(0, two), ivec2(0))).xyz;
    bool right = ip.x + two <= last.x && (ip.x < two || abs(r.z - p.z) < abs(p.z - l.z));
    bool below = ip.y + two <= last.y && (ip.y < two || abs(u.z - p.z) < abs(p.z - b.z));
    vec3 n = cross(right ? r - p : p - l, below ? u - p : p - b);
    if (dot(n, n) < 1e-12) return;
    n = normalize(n);
    if (dot(n, p) > 0.0) n = -n; // towards the eye
    float w = abs(s.proj.w * p.z + s.proj_z_vz.y);
    float pixels = radius * abs(s.proj.x * s.vp.x) * s.dir.w / max(w, 1e-3); // the radius on screen, in target pixels
    pixels = min(pixels, 96.0 * s.dir.w);
    float shown = smoothstep(2.0, 6.0, pixels / s.dir.w); // too far away to see: fades out
    if (shown <= 0.0) return;
    // Sixteen turns of the samples over 4 x 4 pixels, which ao_blur.frag averages: none of the pattern is left to crawl
    // over the surfaces when the camera moves.
    ivec2 cell = ivec2(gl_FragCoord.xy) & 3;
    const int kTurns[16] = int[16](0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5);
    float turn = s.ints.w == 3 ? 0.4 : float(kTurns[cell.y * 4 + cell.x]) / 16.0 * 6.2831853, occlusion = 0.0; // 3: averaged no more
    const int N = 12;
    float rough = 2.0 * abs(eye_z(texelFetch(u_depth, ip, 0).r + 1.0 / 65535.0) - p.z); // the depth's own steps
    for (int i = 0; i < N; ++i) {
        float a = turn + float(i) * 2.399963, q = sqrt((float(i) + 0.5) / float(N));
        ivec2 at = ip + ivec2(floor(vec2(cos(a), sin(a)) * q * pixels / float(down) + 0.5));
        if (any(lessThan(at, ivec2(0))) || any(greaterThan(at, last))) continue; // outside the picture: nothing known
        vec4 there = eye_at(at);
        if (there.w < 0.0) continue;
        vec3 v = there.xyz - p;
        float dist = length(v);
        float close = 1.0 - smoothstep(0.3 * radius, radius, dist); // far in depth: something in front, not a corner
        occlusion += max((dot(n, v) - rough) / max(dist, 1e-3) - 0.15, 0.0) * close;
    }
    o_color.r = clamp(1.0 - shown * occlusion / float(N), 0.0, 1.0);
}
