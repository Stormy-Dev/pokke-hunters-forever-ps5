#version 450
#extension GL_GOOGLE_include_directive : require
// For every pixel of the scene, how much light is left (as kShadowFactorFragment).
#include "shadow.glsl"
#include "ao.glsl"
#include "shadow_kept.glsl"
layout(set = 1, binding = 0) uniform sampler2D u_depth;
layout(set = 2, binding = 0) uniform sampler2D u_map;
layout(set = 3, binding = 0) uniform sampler2D u_kind;
layout(set = 4, binding = 0) uniform sampler2D u_player_map; // or, for s.ints.w 3, what the map's flip kept (it holds no player)
layout(location = 0) out vec4 o_color;
const vec2 kWay[16] = vec2[16](vec2(0.9210610, 0.3894183), vec2(-0.9422099, 0.3350230), vec2(0.4684513, -0.8834893), vec2(0.2513673, 0.9678918), vec2(-0.8391520, -0.5438969), vec2(0.9861616, -0.1657866), vec2(-0.6151775, 0.7883887), vec2(-0.0789364, -0.9968797), vec2(0.7315879, 0.6817471), vec2(-0.9999637, -0.0085183), vec2(0.7430960, -0.6691848), vec2(-0.0959078, 0.9953902), vec2(-0.6016572, -0.7987544), vec2(0.9831942, 0.1825628), vec2(-0.8482961, 0.5295222), vec2(0.2678198, -0.9634690));
// How much of the light a map keeps from a point at depth `here`: its four texels around `uv` each compared, then mixed by
// where the point lies between them, and each from `bias` behind it to twice that, not all at once. Yes or no for one texel,
// with another turn of the samples at every pixel of the screen, flickered wherever the picture moved (branches, the hunter's
// own shadow). The samples lie the same way in the map everywhere now: a still shadow comes out the same from any picture.
float covered(sampler2D map, vec2 uv, float here, float bias) {
    vec2 size = vec2(textureSize(map, 0)), at = uv * size - 0.5, corner = floor(at), f = at - corner;
    vec4 shade = smoothstep(vec4(bias), vec4(2.0 * bias), here - textureGather(map, (corner + 1.0) / size));
    return mix(mix(shade.w, shade.z, f.x), mix(shade.x, shade.y, f.x), f.y);
}
// The shadow (0..1) from one field of the atlas: `at` from its centre along the sun's right, up and direction, `corner` and
// `share` the field's place and side in the atlas, `radius` the samples' in texels.
float small_shadow(vec3 at, float side, vec2 corner, float share, float radius, float bias_world, float turn) {
    vec3 l = vec3(at.xy, -at.z / 3.0) / side;
    if (max(abs(l.x), abs(l.y)) >= 1.0) return 0.0;
    float span = 6.0 * side, texel = 1.0 / float(textureSize(u_player_map, 0).x);
    vec2 uv = corner + (l.xy * 0.5 + 0.5) * share;
    float here = min(l.z * 0.5 + 0.5, 1.0), bias = bias_world / span, shade = 0.0;
    const int N = 12;
    for (int i = N - 1; i >= 0; --i) { // from the outermost in: the first four all dark or all lit, so are the rest, which lie within
        if (i == N - 5 && (shade == 0.0 || shade > 3.999)) return shade * 0.25;
        float a = turn + float(i) * 2.399963, r = radius * sqrt((float(i) + 0.5) / float(N));
        shade += covered(u_player_map, uv + kWay[i] * r * texel, here, bias);
    }
    return shade / float(N);
}
// The player's own shadow here and those of the characters with a field, the darkest of them.
float small_shadows(vec3 v, float bias_world, float turn) {
    vec3 at = vec3(dot(v, s.right.xyz), dot(v, s.up.xyz), dot(v, s.dir.xyz));
    float shade = 0.0;
    if (s.center.w > 0.0) {
        vec3 from = s.center.xyz - s.player_center.xyz;
        shade = small_shadow(at + vec3(dot(from, s.right.xyz), dot(from, s.up.xyz), dot(from, s.dir.xyz)), s.center.w, vec2(0.0), 0.5, 2.5, bias_world, turn);
    }
    for (int i = 0; i < s.figures.x && shade < 1.0; ++i) {
        vec4 field = s.figure[i], place = s.figure_at[i];
        vec3 from = at - field.xyz;
        // Beside it, or nearer to the sun than it.
        if (max(max(abs(from.x), abs(from.y)), from.z * 0.5) >= place.z) continue;
        float here = small_shadow(from, field.w, place.xy, field.w > 401.0 ? 0.5 : 0.25, place.w, bias_world, turn);
        float drop = s.player_center.w; // as in the big map: far below, no shadow
        shade = max(shade, here * (1.0 - smoothstep(0.6 * drop, drop, -from.z)));
    }
    return shade;
}
// The point drawn at a pixel of the picture, in the map's eye space, from the box's centre; w: its distance from the eye.
vec4 point_at(ivec2 ip) {
    float ze = eye_z(texelFetch(u_depth, ip, 0).r), w = s.proj.w * ze + s.proj_z_vz.y;
    vec2 ndc = ((vec2(ip) + 0.5) / s.dir.w - s.vp.zw) / s.vp.xy;
    vec3 x = vec3(ndc.x * w / s.proj.x, ndc.y * w / s.proj.y, ze) - s.t.xyz;
    return vec4(vec3(dot(s.rc0.xyz, x), dot(s.rc1.xyz, x), dot(s.rc2.xyz, x)) - s.center.xyz, abs(ze));
}
// How much deeper in the map the surface goes along the map's x and y (by the neighbours on the same side of an edge): a
// sample away from the point is compared with the surface there. With the point's own depth, ground that slopes away from
// the sun shaded itself in specks at the wide soft edges.
vec2 slope_at(ivec2 ip, vec4 p) {
    ivec2 last = textureSize(u_depth, 0) - 1;
    vec4 r = point_at(min(ip + ivec2(1, 0), last)), l = point_at(max(ip - ivec2(1, 0), ivec2(0)));
    vec4 u = point_at(min(ip + ivec2(0, 1), last)), b = point_at(max(ip - ivec2(0, 1), ivec2(0)));
    vec3 n = cross(abs(r.w - p.w) < abs(p.w - l.w) ? r.xyz - p.xyz : p.xyz - l.xyz,
                   abs(u.w - p.w) < abs(p.w - b.w) ? u.xyz - p.xyz : p.xyz - b.xyz);
    float up = dot(n, s.dir.xyz);
    vec2 slope = vec2(dot(n, s.right.xyz), dot(n, s.up.xyz)) / (abs(up) < 1e-9 ? 1e-9 : up);
    return slope * min(1.0, 2.0 / max(length(slope), 1e-6));
}
// g and b: the distance from the eye, by which the pictures in between (shadow_kept.glsl) and the blur tell the surfaces apart.
vec4 result(float left, float share, float ze) {
    return vec4(left, pack_distance(abs(ze)), share);
}
void main() {
    float darkness = s.up.w, pixel = s.dir.w, u_bias = s.half_side.w, drop = s.player_center.w, soft = s.rc0.w;
    o_color = vec4(1.0, 1.0, 1.0, 0.0); // alpha: how much of the shadow here is the scenery's (only that is blurred afterwards)
    ivec2 ip = ivec2(gl_FragCoord.xy) * s.ints.x;
    float d = texelFetch(u_depth, ip, 0).r;
    if (d >= 0.99995) { // the sky
        o_color.gb = pack_distance(kAoFar);
        return;
    }
    float ze = eye_z(d);
    float dark = darkness * (s.fog.z > 0.0 ? pow(clamp((ze + s.fog.x) * s.fog.y, 0.0, 1.0), s.fog.z) : 1.0);
    float w = s.proj.w * ze + s.proj_z_vz.y;
    vec2 ndc = ((vec2(ip) + 0.5) / pixel - s.vp.zw) / s.vp.xy;
    vec3 x = vec3(ndc.x * w / s.proj.x, ndc.y * w / s.proj.y, ze) - s.t.xyz;
    vec3 v = vec3(dot(s.rc0.xyz, x), dot(s.rc1.xyz, x), dot(s.rc2.xyz, x)) - s.center.xyz;
    if (s.ints.w == 3) {
        vec2 kept;
        if (kept_at(u_player_map, v + s.center.xyz, s.ints.x, kept)) {
            o_color = result(kept.x, kept.y, ze);
            return;
        }
    }
    vec3 l = vec3(dot(v, s.right.xyz) / s.half_side.x, dot(v, s.up.xyz) / s.half_side.y, -dot(v, s.dir.xyz) / s.half_side.z);
    float edge = max(abs(l.x), abs(l.y));
    float step_size = abs(eye_z(d + 1.0 / 65535.0) - ze); // one step of the GE's depth, as a distance
    const float turn = 0.4;
    float player = small_shadows(v, u_bias + 1.5 * step_size, turn);
    o_color = result(1.0 - dark * player, 0.0, ze);
    if (edge >= 1.0 || abs(l.z) >= 1.0) return;
    vec2 uv = l.xy * 0.5 + 0.5;
    // The flip before's map, mixed over the shown one's: where nothing but the kept scenery lies in either (no sample below
    // goes farther than an eighth of a tile), both say the same, and it is there already.
    if (s.ints.w == 2) {
        uvec4 at = uvec4(clamp(vec4(uv - 0.13 / 32.0, uv + 0.13 / 32.0) * 32.0, 0.0, 31.0));
        uint rows = 0u;
        for (uint y = at.y; y <= at.w; ++y) rows |= s.tiles[y >> 2][y & 3u];
        if ((rows >> at.x & 1u) == 0u && (rows >> at.z & 1u) == 0u) discard;
    }
    float here = l.z * 0.5 + 0.5, span = 2.0 * s.half_side.z;
    float texel = 1.0 / float(textureSize(u_map, 0).x);
    // The radii below are in texels of the biggest map: a smaller one keeps the same softness, with its own coarser texels.
    float fine = float(textureSize(u_map, 0).x) / 8192.0;
    float bias = (u_bias / sqrt(fine) + 1.5 * step_size) / span;
    vec2 slope = slope_at(ip, vec4(v, abs(ze))) * 2.0 * s.half_side.xy / span; // in the map's depth, for all of its width
    float shade = 0.0;
    float blockers = 0.0, found = 0.0, scenery = 0.0;
    for (int i = 0; i < 8; ++i) {
        float a = turn + float(i) * 2.399963, q = (float(i) + 0.5) / 8.0, r = 24.0 * fine * q * q;
        vec2 at = uv + kWay[i] * r * texel;
        float gap = here + min(dot(slope, at - uv), 0.0) - textureLod(u_map, at, 0.0).r;
        float hit = smoothstep(bias, 2.0 * bias, gap);
        blockers += hit * gap * span;
        found += hit;
        if (hit > 0.0) scenery += hit * textureLod(u_kind, at, 0.0).r;
    }
    // None of the eight met anything: under leaves they often fall into the gaps, where the wider look below still finds shade.
    // Lit at once, those places were hard white holes in the soft shade, as blocky as the map and moving with it at every step.
    // Only the scenery's shade is looked for there: the characters' sharper shadows get no hem.
    bool missed = found < 1e-3;
    float share = missed ? 1.0 : scenery / found; // characters and objects keep their shadows sharper
    float radius = min(soft + blockers / max(found, 1e-3) * mix(0.005, 0.03, share) / (2.0 * s.half_side.x * texel), 32.0 * fine);
    radius = max(radius, 16.0 * fine * share);
    const int N = 16;
    vec2 size = vec2(textureSize(u_map, 0));
    float rim = 0.0;
    for (int i = 11; i < 16; ++i) {
        vec2 at = uv + kWay[i] * (radius * sqrt((float(i) + 0.5) / float(N))) * texel;
        vec2 px = at * size - 0.5, corner = floor(px), f = px - corner;
        vec4 gap = here - textureGather(u_map, (corner + 1.0) / size);
        vec4 hit = smoothstep(vec4(bias), vec4(2.0 * bias), gap + min(dot(slope, at - uv), 0.0)) * (1.0 - smoothstep(vec4(0.6 * drop), vec4(drop), gap * span));
        float part = mix(mix(hit.w, hit.z, f.x), mix(hit.x, hit.y, f.x), f.y);
        rim += missed && part > 0.0 ? part * textureLod(u_kind, at, 0.0).r : part;
    }
    bool same = found > 7.999 && rim > 4.999;
    shade = same ? 16.0 : rim;
    for (int i = 0; i < 11 && !same; ++i) {
        vec2 at = uv + kWay[i] * (radius * sqrt((float(i) + 0.5) / float(N))) * texel;
        vec2 px = at * size - 0.5, corner = floor(px), f = px - corner;
        vec4 gap = here - textureGather(u_map, (corner + 1.0) / size);
        vec4 hit = smoothstep(vec4(bias), vec4(2.0 * bias), gap + min(dot(slope, at - uv), 0.0)) * (1.0 - smoothstep(vec4(0.6 * drop), vec4(drop), gap * span));
        float part = mix(mix(hit.w, hit.z, f.x), mix(hit.x, hit.y, f.x), f.y);
        shade += missed && part > 0.0 ? part * textureLod(u_kind, at, 0.0).r : part;
    }
    shade *= (1.0 - smoothstep(0.9, 1.0, edge)) / float(N);
    o_color = result(1.0 - dark * max(shade, player), share, ze);
}
