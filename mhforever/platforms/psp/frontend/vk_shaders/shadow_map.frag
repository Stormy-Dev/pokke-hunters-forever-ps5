#version 450
#extension GL_GOOGLE_include_directive : require
// Cut-outs keep the shape of their leaves: the texels the game's alpha test throws away are thrown away here too
// (as kShadowMapFragment).
#include "shadow.glsl"
layout(location = 0) in vec2 v_uv;
layout(set = 1, binding = 0) uniform sampler2D u_tex;
layout(push_constant) uniform Piece {
    vec4 uv_xform;
    ivec4 alpha;  // function (1: nothing is thrown away), reference, mask, clamp s
    ivec4 other;  // clamp t; scenery (1: its shadows have soft edges even close to it)
} p;
layout(location = 0) out vec4 o_color;
bool compare(int f, int a, int b) {
    if (f == 0) return false;
    if (f == 1) return true;
    if (f == 2) return a == b;
    if (f == 3) return a != b;
    if (f == 4) return a < b;
    if (f == 5) return a <= b;
    if (f == 6) return a > b;
    return a >= b;
}
void main() {
    if (p.alpha.x != 1) {
        ivec2 size = textureSize(u_tex, 0);
        ivec2 t = ivec2(floor((v_uv * p.uv_xform.xy + p.uv_xform.zw) * vec2(size)));
        t.x = p.alpha.w != 0 ? clamp(t.x, 0, size.x - 1) : ((t.x % size.x) + size.x) % size.x;
        t.y = p.other.x != 0 ? clamp(t.y, 0, size.y - 1) : ((t.y % size.y) + size.y) % size.y;
        int a = int(clamp(texelFetch(u_tex, t, 0).a, 0.0, 1.0) * 255.0 + 0.5) & p.alpha.z;
        if (!compare(p.alpha.x, a, p.alpha.y & p.alpha.z)) discard;
    }
    // Pushed away from the sun by its slope in the map, so that the scenery does not shadow itself, with a limit.
    float slope = max(abs(dFdx(gl_FragCoord.z)), abs(dFdy(gl_FragCoord.z)));
    gl_FragDepth = min(gl_FragCoord.z + min(3.0 * slope, s.right.w), 1.0);
    o_color = vec4(float(p.other.y));
}
