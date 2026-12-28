#version 450
// What is beside a picture narrower (or less high) than its view: its own outermost pixels, run on outward, softer and a
// little darker with the distance (VulkanBackend::sides). Only kEdge PSP pixels of each side are ever used, so that no window,
// title or text of the picture is repeated. Two passes over blur.vert: first the strip of those edges, then the sides.
layout(location = 0) in vec2 v_uv;
layout(set = 0, binding = 0) uniform sampler2D u_tex;    // the picture; then the strip
layout(set = 1, binding = 0) uniform sampler2D u_before; // the sides shown last
layout(push_constant) uniform Sides {
    vec2 uv_off;
    vec2 uv_scale; // the strip: the picture's part of its texture (v_uv ends there)
    float share;   // the sides: how much of the view the picture takes, across them; 0: the strip
    float upright; // 1: the sides are above and below
    float follow;  // how much of the way to this picture's sides they go (1: at once)
} p;
layout(location = 0) out vec4 o_color;

const float kEdge = 8.0;     // the strip's texels for each side, one PSP pixel each
const float kRows = 272.0;   // and along the edge
const float kSoft = 0.13;    // the blur along the edge, at its widest: its sigma, of the edge's length
const float kSoftens = 0.10; // how soon it gets there, of the side's width
const float kDarker = 0.45;  // how much darker at the view's edge
const float kApart = 0.15;   // how far the sides shown may be from the picture's, of its brightness

vec4 strip() {
    vec2 at = gl_FragCoord.xy; // x across, y along the edge, whichever way the sides lie
    float across = p.upright > 0.5 ? 272.0 : 480.0;
    float column = floor(at.x);
    float from = column < kEdge ? column : across - 2.0 * kEdge + column;
    vec3 sum = vec3(0.0);
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            vec2 uv = vec2((from + (float(x) + 0.5) * 0.25) / across, (floor(at.y) + (float(y) + 0.5) * 0.25) / kRows);
            sum += textureLod(u_tex, (p.upright > 0.5 ? uv.yx : uv) * p.uv_scale, 0.0).rgb;
        }
    }
    return vec4(sum * 0.0625, 1.0);
}

void main() {
    if (p.share <= 0.0) {
        o_color = strip();
        return;
    }
    vec2 at = p.upright > 0.5 ? v_uv.yx : v_uv; // across the sides, along the edge
    float beyond = abs(at.x - 0.5) - 0.5 * p.share;
    if (beyond < -0.02) { // under the picture
        o_color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    beyond = max(beyond, 0.0);
    float side = 0.5 - 0.5 * p.share;
    // In PSP pixels from the edge: mirrored there, and never farther in than kEdge.
    float across = p.upright > 0.5 ? 272.0 : 480.0;
    float from = clamp(kEdge * (1.0 - exp(-beyond / p.share * across / kEdge)), 0.5, kEdge - 0.5) / (2.0 * kEdge);
    float u = at.x < 0.5 ? from : 1.0 - from;
    float far = 1.0 - exp(-beyond / (side * kSoftens));
    float sigma = far * kSoft * kRows;
    // Two rows a step, each read in their middle: no row is left out, however wide the blur.
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    if (sigma < 0.5) {
        sum = textureLod(u_tex, vec2(u, at.y), 0.0).rgb;
        weights = 1.0;
    } else {
        int steps = int(ceil(sigma * 1.25));
        for (int i = -steps; i < steps; ++i) {
            float d = 2.0 * float(i) + 1.0;
            float w = exp(-0.5 * d * d / (sigma * sigma));
            sum += textureLod(u_tex, vec2(u, at.y + d / kRows), 0.0).rgb * w;
            weights += w;
        }
    }
    vec3 now = sum / max(weights, 1e-6) * (1.0 - kDarker * beyond / side);
    // Calmer than a moving picture's edge, the more the farther out, but never far from it: a fade is dark (and light) at once.
    vec3 before = clamp(texture(u_before, v_uv).rgb, now * (1.0 - kApart), now * (1.0 + kApart));
    vec3 step_to = (now - before) * mix(1.0, p.follow, far);
    vec3 least = min(abs(now - before), vec3(1.0 / 255.0)); // 8 bits would never get there with less
    o_color = vec4(before + sign(now - before) * max(abs(step_to), least), 1.0);
}
