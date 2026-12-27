#version 450
#extension GL_GOOGLE_include_directive : require
// As kShadowFacingFragment.
#include "shadow.glsl"
layout(location = 0) in float v_reach;
layout(location = 1) in float v_fog;
layout(location = 2) in float v_ze;
layout(set = 1, binding = 0) uniform sampler2D u_depth;
layout(location = 0) out vec4 o_color;
void main() {
    bool clearing = s.ints.w != 0;
    float scene = texelFetch(u_depth, ivec2(gl_FragCoord.xy) * s.ints.x, 0).r;
    if (clearing && abs(scene - gl_FragCoord.z) > 0.0004) discard;
    float spare = max(abs(dFdx(gl_FragCoord.z)), abs(dFdy(gl_FragCoord.z))) + 8.0 / 16777216.0;
    bool exact = v_reach > 1.5;
    if (!clearing && exact && abs(abs(eye_z(scene)) - abs(v_ze)) > 40.0) discard;
    if (!clearing && gl_FragCoord.z > scene + spare) discard;
    float reach = exact ? v_reach - 2.0 : v_reach;
    o_color = vec4(vec3(1.0 - s.up.w * v_fog * (1.0 - reach)), 1.0);
}
