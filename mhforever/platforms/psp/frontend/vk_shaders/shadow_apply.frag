#version 450
#extension GL_GOOGLE_include_directive : require
// The shadows and the ambient occlusion (shadow_soft.frag) multiplied into the picture, brought up to full size by depth. Both
// in one pass: each alone wrote the whole picture.
#include "shadow.glsl"
#include "ao.glsl"
layout(set = 1, binding = 0) uniform sampler2D u_depth;
layout(set = 2, binding = 0) uniform sampler2D u_shade;
layout(location = 0) out vec4 o_color;
void main() {
    ivec2 full = ivec2(gl_FragCoord.xy);
    vec2 at = vec2(full) / float(s.ints.x), corner = floor(at), f = at - corner; // its pixel k was worked out at the picture's k * down
    vec2 uv = (corner + 1.0) / vec2(textureSize(u_shade, 0));
    vec4 shades = textureGather(u_shade, uv, 0);
    vec2 least = min(shades.xy, shades.zw), most = max(shades.xy, shades.zw);
    least.x = min(least.x, least.y), most.x = max(most.x, most.y);
    if (least.x == 1.0) discard; // all lit: the picture stays as it is
    vec4 weight = vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y));
    if (most.x - least.x > 1.5 / 255.0) { // not all the same: from those on about the same surface
        float here = abs(eye_z(texelFetch(u_depth, full, 0).r));
        vec4 g = textureGather(u_shade, uv, 1), b = textureGather(u_shade, uv, 2), v = (floor(g * 255.0 + 0.5) * 256.0 + floor(b * 255.0 + 0.5)) / 65535.0;
        weight = (weight + 0.02) * (exp(-min(abs(v * v * kAoFar - here) * (250.0 / max(here, 1.0)), vec4(30.0))) + 1e-7);
        weight /= dot(weight, vec4(1.0));
    }
    o_color = vec4(vec3(dot(shades, weight)), 1.0);
}
