#version 450
#extension GL_GOOGLE_include_directive : require
// A map of the shadows: the pieces seen from the sun (as kShadowMapVertex; depth 0..1, as OpenGL's -1..1 comes out).
#include "shadow.glsl"
layout(location = 0) in vec3 a_eye;
layout(location = 1) in vec2 a_uv;
layout(location = 0) out vec2 v_uv;
void main() {
    vec3 d = a_eye - s.center.xyz;
    gl_Position = vec4(dot(d, s.right.xyz) / s.half_side.x, dot(d, s.up.xyz) / s.half_side.y,
                       -dot(d, s.dir.xyz) / s.half_side.z * 0.5 + 0.5, 1.0);
    v_uv = a_uv;
}
