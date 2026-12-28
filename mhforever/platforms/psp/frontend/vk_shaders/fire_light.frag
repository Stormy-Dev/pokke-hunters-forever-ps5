#version 450
#extension GL_GOOGLE_include_directive : require
// The warm light of a fire on what is around it: how much brighter each pixel gets (the blending multiplies it with the
// picture), by how far its surface is from the flame.
#include "fire.glsl"
layout(set = 0, binding = 0) uniform sampler2D u_depth;
layout(location = 0) in vec2 v_at;
layout(location = 1) flat in vec4 v_fire;
layout(location = 2) flat in vec4 v_centre;
layout(location = 0) out vec4 o_color;
void main() {
    float d = texelFetch(u_depth, ivec2(gl_FragCoord.xy), 0).r;
    float z = eye_z(d), w = p.proj.y * z + p.proj.w;
    vec3 at = vec3((gl_FragCoord.xy * p.pixels.xy - p.vp.zw) * w / p.vp.xy, z);
    vec3 away = (at - v_centre.xyz) / v_centre.w;
    float near = max(1.0 - dot(away, away), 0.0);
    if (near <= 0.0) discard;
    vec3 light = vec3(0.21, 0.105, 0.03) * near * near * v_fire.z * v_fire.w;
    light += (fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5) / 255.0;
    o_color = vec4(max(light, vec3(0.0)), 1.0);
}
