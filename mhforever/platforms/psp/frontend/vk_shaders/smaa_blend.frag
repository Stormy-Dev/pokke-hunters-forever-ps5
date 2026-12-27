#version 450
// SMAA pass 3: each pixel next to an edge mixed with the neighbour its weights say (SMAANeighborhoodBlendingPS of
// third_party/smaa/SMAA.hlsl). Drawn over the picture, read from a copy of it. Worked out for the list's pixels alone and
// written into the picture from there, it took longer than the copy and this.
layout(set = 0, binding = 0) uniform sampler2D u_color;
layout(set = 1, binding = 0) uniform sampler2D u_weights;
layout(set = 2, binding = 0) uniform sampler2D u_edges;
layout(push_constant) uniform Smaa { vec4 metrics; } p;
layout(location = 0) out vec4 o_color;
void main() {
    ivec2 at = ivec2(gl_FragCoord.xy), last = ivec2(p.metrics.zw) - 1, right = min(at + ivec2(1, 0), last), below = min(at + ivec2(0, 1), last);
    // The weights hold only where there is an edge: the pixel's own, its right neighbour's to the left, the one's below above.
    vec2 own = texelFetch(u_edges, at, 0).rg;
    float beside = texelFetch(u_edges, right, 0).r, under = texelFetch(u_edges, below, 0).g;
    // No edge near: the picture has this pixel's colour already.
    if (own.x + own.y + beside + under == 0.0) discard;
    vec4 a = vec4(beside > 0.0 ? texelFetch(u_weights, right, 0).a : 0.0, under > 0.0 ? texelFetch(u_weights, below, 0).g : 0.0, 0.0, 0.0);
    if (own.x + own.y > 0.0) a.wz = texelFetch(u_weights, at, 0).xz;
    if (dot(a, vec4(1.0)) < 1e-5) discard;
    bool across = max(a.x, a.z) > max(a.y, a.w);
    vec4 offset = across ? vec4(a.x, 0.0, a.z, 0.0) : vec4(0.0, a.y, 0.0, a.w);
    vec2 weight = across ? a.xz : a.yw;
    weight /= weight.x + weight.y;
    vec4 from = (gl_FragCoord.xy * p.metrics.xy).xyxy + offset * vec4(p.metrics.xy, -p.metrics.xy);
    o_color = weight.x * textureLod(u_color, from.xy, 0.0) + weight.y * textureLod(u_color, from.zw, 0.0);
}
