// A flame worked out for every pixel, its light added to the picture: several tongues over a round foot, bent and torn by noise that
// rises through them, and a soft glow around it. The scene's depth hides it, softly where it meets something.
#include "fire.glsl"
layout(set = 0, binding = 0) uniform sampler2D u_depth;
layout(location = 0) in vec2 v_at;
layout(location = 1) flat in vec4 v_fire;
layout(location = 2) flat in vec4 v_centre;
layout(location = 0) out vec4 o_color;

// Noise that repeats every 64: the time, which runs from 0 to 1024 s at sixteenths a second, joins its start.
float corner(uvec2 c) {
    c &= 63u;
    uint h = c.x * 0x9E3779B1u ^ c.y * 0x85EBCA77u;
    h = (h ^ h >> 15u) * 0x2C1B3C6Du;
    h = (h ^ h >> 12u) * 0x297A2D39u;
    return float((h ^ h >> 15u) >> 8u) / 16777216.0;
}
float noise(vec2 at) {
    vec2 cell = floor(at), f = at - cell;
    uvec2 c = uvec2(ivec2(cell));
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(corner(c), corner(c + uvec2(1, 0)), f.x), mix(corner(c + uvec2(0, 1)), corner(c + uvec2(1, 1)), f.x), f.y);
}
float cloud(vec2 at) { return noise(at) * 0.55 + noise(at * 2.0 + 17.0) * 0.3 + noise(at * 4.0 + 41.0) * 0.15; }

void main() {
    float scene = abs(eye_z(texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r)), here = abs(eye_z(gl_FragCoord.z));
    float height = v_centre.w * 0.25; // of the game's picture, in the world's units
    float leans = v_centre.x; // seen from well above (fire.hpp): one round tongue, and denser, as it burns before its embers and the ground
    float u = (v_at.x - 0.5) * 2.0, v = v_at.y, power = v_fire.z;
    vec3 light = vec3(0.0);
#ifdef GLOW
    float glows = 0.0; // how far above white an HDR display may show it: the hot middle, not the red tips nor the light around it
#endif
    float covers = 0.0; // how much of what is behind it the flame hides: without it a bright wall burns its colours out
    if (scene > here && abs(u) < 1.3 && v > -0.16 && v < 1.02) {
        float o = v_fire.x, t = v_fire.y;
        float x = u + (cloud(vec2(u * 1.6 + o, v * 1.8 - t * 1.5625)) - 0.5) * (0.15 + v) * 1.1;
        float n = cloud(vec2(x * 2.6 + o + 9.0, v * 2.2 - t * 2.6875)) - 0.5;
        float tongue = cloud(vec2(x * 2.2 + o + 30.0, v * 0.5 - t));
        float across = x / (0.95 - leans * (0.1 + 0.5 * clamp(v, 0.0, 1.0))); // the foot's half width
        float high = 1.05 * pow(max(1.0 - across * across, 0.0), 0.8) * (0.35 + 1.3 * tongue); // the flame's height here
        float up = (v + 0.02) / max(high, 0.001);
        float heat = clamp((1.0 - up) * 1.25 + n * 1.6 * clamp(0.6 + up, 0.0, 1.0), 0.0, 1.0) *
                     clamp((v + 0.08 - 0.25 * u * u + 0.1 * n) * 5.5, 0.0, 1.0) * // a round foot
                     clamp((1.0 - abs(across)) * mix(3.5, 1.8, leans), 0.0, 1.0) * clamp((1.02 - v) * 4.0, 0.0, 1.0) * power;
        float soft = smoothstep(0.0, 0.12 * height, scene - here);
        covers = mix(0.7, 0.85, leans) * clamp(heat * mix(1.6, 2.6, leans), 0.0, 1.0) * soft;
        heat *= 0.86 + 0.7 * n; // brighter and darker streaks within it
#ifdef GLOW
        glows = smoothstep(0.2, 0.95, heat) * soft;
#endif
        light = vec3(clamp(heat * 2.4, 0.0, 1.0), pow(clamp(heat * 1.55 - 0.22, 0.0, 1.0), 1.2), 0.8 * clamp(heat * 1.3 - 0.72, 0.0, 1.0)) *
                soft;
    }
#ifdef GLOW
    if (glows < 0.004) discard;
    o_color = vec4(glows);
#else
    if (v_fire.w > 0.0) {
        vec2 r = vec2(u * 0.875, (v - 0.36) * 1.5);
        float far = dot(r, r);
        // Nothing of it at the sheet's edge, and none over what stands well in front of the flame.
        float glow = (0.20 * exp(-far * 3.2) + 0.10 * exp(-far * 0.9)) * clamp(1.0 - far * 0.21, 0.0, 1.0);
        light += vec3(1.0, 0.47, 0.13) * glow * power * v_fire.w * smoothstep(-0.8 * height, 0.3 * height, scene - here);
    }
    if (max(light.r, light.g) < 0.002) discard;
    // Less than one step of the picture's colours apart, so that the glow has no rings.
    light += (fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5) / 255.0;
    o_color = vec4(max(light, vec3(0.0)), covers);
#endif
}
