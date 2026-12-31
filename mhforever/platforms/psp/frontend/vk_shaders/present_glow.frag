#version 450
// present.frag for a picture some of which an HDR display shows brighter than white. How much goes on in the alpha: 1 none, 0
// all there is, so that whatever is blended over it takes it away.
layout(location = 0) in vec2 v_uv;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(set = 1, binding = 0) uniform sampler2D u_glow;
layout(push_constant) uniform Present {
    vec2 uv_max;
    float alpha;
    float own; // not 0: the picture has it in its own alpha already (a player's in split screen)
} p;
layout(location = 0) out vec4 o_color;
void main() {
    vec4 c = texture(u_tex, v_uv);
    o_color = vec4(c.rgb, p.own != 0.0 ? c.a : 1.0 - texture(u_glow, v_uv).r);
}
