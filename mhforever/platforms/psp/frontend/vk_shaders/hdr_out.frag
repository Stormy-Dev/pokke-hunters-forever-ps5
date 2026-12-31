#version 450
// The window's finished picture for an HDR10 display, the one place where it is converted (hdr_color.hpp has the same in C++,
// for the tests): the picture's values to light as an SDR display makes it (a power curve), white at `white` nits and up to
// `brightest` where the alpha says so (present_glow.frag), BT.709's primaries to BT.2020's, then SMPTE ST 2084 (PQ).
layout(set = 0, binding = 0) uniform sampler2D u_picture;
layout(push_constant) uniform Hdr {
    vec4 present; // present.vert's
    float white, brightest, gamma;
    float pq; // 0: the display lost its HDR while playing, the picture goes out as it is
} p;
layout(location = 0) out vec4 o_color;
void main() {
    vec4 c = texelFetch(u_picture, ivec2(gl_FragCoord.xy), 0);
    if (p.pq == 0.0) {
        o_color = vec4(c.rgb, 1.0);
        return;
    }
    vec3 nits = pow(c.rgb, vec3(p.gamma)) * mix(p.brightest, p.white, c.a);
    nits = vec3(dot(nits, vec3(0.6274039, 0.3292830, 0.0433131)), dot(nits, vec3(0.0690973, 0.9195404, 0.0113623)),
                dot(nits, vec3(0.0163914, 0.0880133, 0.8955953)));
    vec3 y = pow(nits / 10000.0, vec3(0.1593017578125));
    o_color = vec4(pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375)), 1.0);
}
