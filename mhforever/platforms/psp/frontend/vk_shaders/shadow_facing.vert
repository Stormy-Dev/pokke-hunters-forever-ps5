#version 450
#extension GL_GOOGLE_include_directive : require
// The surfaces turned away from the sun, drawn over the factor against the scene's depth (as kShadowFacingVertex; depth
// 0..1 where OpenGL's is -1..1).
#include "shadow.glsl"
layout(location = 0) in vec3 a_eye;
layout(location = 1) in float a_reach;
layout(location = 2) in float a_depth; // what to add to the depth worked out here to get the one the game drew it with
layout(location = 0) out float v_reach;
layout(location = 1) out float v_fog;
layout(location = 2) out float v_ze;
void main() {
    vec3 m = s.f0.xyz * a_eye.x + s.f1.xyz * a_eye.y + s.f2.xyz * a_eye.z + s.ft.xyz;
    vec3 e = vec3(dot(m, vec3(s.rc0.x, s.rc1.x, s.rc2.x)), dot(m, vec3(s.rc0.y, s.rc1.y, s.rc2.y)),
                  dot(m, vec3(s.rc0.z, s.rc1.z, s.rc2.z))) + s.t.xyz;
    float w = s.proj.w * e.z + s.proj_z_vz.y;
    vec2 pixel = e.xy * s.proj.xy / w * s.vp.xy + s.vp.zw;
    float e_length = max(length(e), 1.0);
    float ze = s.ints.w != 0 ? e.z : e.z * max(1.0 - 40.0 / e_length, 0.0);
    float z = ((s.proj.z * ze + s.proj_z_vz.x) / (s.proj.w * ze + s.proj_z_vz.y) * s.proj_z_vz.z + s.proj_z_vz.w) / 65535.0 + a_depth;
    gl_Position = vec4((pixel / s.size.zw * 2.0 - 1.0) * w, z * w, w);
    v_reach = a_reach;
    v_ze = e.z;
    v_fog = s.fog.z > 0.0 ? pow(clamp((e.z + s.fog.x) * s.fog.y, 0.0, 1.0), s.fog.z) : 1.0;
}
