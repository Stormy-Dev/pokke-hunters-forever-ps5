#version 450
#extension GL_GOOGLE_include_directive : require
// A wide mean of ao.frag's occlusion along the surface, once across and once down (s.ints.y: 0, 1): occlusion changes slowly,
// and what is left of the samples' pattern crawls over walls and ground when the camera moves. The surface is followed in
// 1 / distance, which a plane changes evenly across the picture: ground seen flat is averaged too. Where little of the
// same surface is around (leaves, the rails of a fence), it takes the mean of all that is there: its few pixels come and go
// between pictures, and with a shade of their own they flicker against what stands behind.
#include "shadow.glsl"
#include "ao.glsl"
layout(set = 1, binding = 0) uniform sampler2D u_ao;
layout(location = 0) out vec4 o_color;
void main() {
    ivec2 ip = ivec2(gl_FragCoord.xy), last = textureSize(u_ao, 0) - 1;
    ivec2 way = s.ints.y == 0 ? ivec2(1, 0) : ivec2(0, 1);
    vec4 c = texelFetch(u_ao, ip, 0);
    float here = max(unpack_distance(c.gb), 1.0);
    float a = 1.0 / max(unpack_distance(texelFetch(u_ao, min(ip + 2 * way, last), 0).gb), 1.0) - 1.0 / here;
    float b = 1.0 / here - 1.0 / max(unpack_distance(texelFetch(u_ao, max(ip - 2 * way, ivec2(0)), 0).gb), 1.0);
    float slope = 0.5 * (abs(a) < abs(b) ? a : b), total = 0.0, weight = 0.0, any_total = 0.0, all = 0.0;
    for (int i = -8; i <= 8; ++i) {
        ivec2 at = ip + i * way;
        if (any(lessThan(at, ivec2(0))) || any(greaterThan(at, last))) continue;
        float g = exp(-float(i * i) / 32.0);
        vec3 t = texelFetch(u_ao, at, 0).rgb;
        float expected = 1.0 / max(1.0 / here + slope * float(i), 1.0 / kAoFar);
        float w = g * same_surface(unpack_distance(t.gb), expected);
        total += t.r * w;
        weight += w;
        any_total += t.r * g;
        all += g;
    }
    o_color = vec4(mix(any_total / all, total / weight, smoothstep(0.15, 0.45, weight / all)), c.gba);
}
