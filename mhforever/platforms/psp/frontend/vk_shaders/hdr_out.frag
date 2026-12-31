#version 450
// The window's finished picture for an HDR10 display, the one place where it is converted (hdr_color.hpp has the same in C++,
// for the tests): the picture's values to light as an SDR display makes it (a power curve), white at `white` nits and up to
// `brightest` where the alpha says so (present_glow.frag), BT.709's primaries to BT.2020's, then SMPTE ST 2084 (PQ).
layout(set = 0, binding = 0) uniform sampler2D u_picture;
layout(push_constant) uniform Hdr {
    vec4 present; // present.vert's
    float white, brightest, gamma;
    float pq; // 0: the display lost its HDR while playing, the picture goes out as it is
    float effects; // nits of the brightest effect
    float pattern; // the menu's test picture (hdr::Pattern), 0 none
} p;
layout(location = 0) out vec4 o_color;

// The test picture of the menu's HDR page, in nits of BT.709's primaries, `at` 0..1 across it. The menu keeps this part free.
const vec4 kPattern = vec4(0.236, 0.56, 0.953, 0.905); // of the window: left, top, right, bottom
vec3 pattern(vec2 at, float aspect) {
    vec2 q = (at - 0.5) * vec2(aspect, 1.0);
    if (p.pattern < 1.5) { // as bright as the display gets, and a sign at `brightest`: gone where that is more than it can show
        float d = abs(q.x) + abs(q.y);
        return vec3(d < 0.36 && (d > 0.24 || d < 0.12) ? p.brightest : 10000.0);
    }
    if (p.pattern < 2.5) { // a page with lines of writing, over steps from black to white
        if (abs(q.x) < 0.42 && abs(q.y) < 0.36) {
            bool line = abs(q.x) < 0.34 && fract((q.y + 0.36) * 9.0) > 0.62 && abs(q.y) < 0.30;
            return vec3(line ? 0.02 : 1.0) * p.white;
        }
        return vec3(pow(floor(at.x * 12.0) / 11.0, p.gamma) * 0.5 * p.white);
    }
    vec3 c = vec3(0.004, 0.005, 0.008) * p.white; // night, a page's white for comparison, and three lights
    if (abs(q.x + aspect * 0.36) < 0.10 && abs(q.y) < 0.14) return vec3(p.white);
    float most = max(p.effects, p.white);
    for (int i = 0; i < 3; ++i) {
        float r = length(q - vec2(aspect * (-0.08 + 0.21 * float(i)), 0.0)) / (0.16 + 0.05 * float(i));
        c += most * exp(-r * r * 5.0) * mix(vec3(1.0, 0.30, 0.06), vec3(1.0, 0.85, 0.60), exp(-r * r * 14.0));
    }
    return min(c, vec3(most));
}

void main() {
    vec4 c = texelFetch(u_picture, ivec2(gl_FragCoord.xy), 0);
    if (p.pq == 0.0) {
        o_color = vec4(c.rgb, 1.0);
        return;
    }
    vec3 nits = pow(c.rgb, vec3(p.gamma)) * mix(p.brightest, p.white, c.a);
    if (p.pattern > 0.5) {
        vec2 size = vec2(textureSize(u_picture, 0)), at = (gl_FragCoord.xy / size - kPattern.xy) / (kPattern.zw - kPattern.xy);
        vec2 part = (kPattern.zw - kPattern.xy) * size;
        if (all(greaterThanEqual(at, vec2(0.0))) && all(lessThan(at, vec2(1.0)))) nits = pattern(at, part.x / part.y);
    }
    nits = vec3(dot(nits, vec3(0.6274039, 0.3292830, 0.0433131)), dot(nits, vec3(0.0690973, 0.9195404, 0.0113623)),
                dot(nits, vec3(0.0163914, 0.0880133, 0.8955953)));
    vec3 y = pow(nits / 10000.0, vec3(0.1593017578125));
    o_color = vec4(pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375)), 1.0);
}
