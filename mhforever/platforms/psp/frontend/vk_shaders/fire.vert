#version 450
#extension GL_GOOGLE_include_directive : require
#include "fire.glsl"
layout(location = 0) in vec4 a_pos;    // as draw.vert's: x, y in PSP pixels, z 0..65535, 1/w
layout(location = 1) in vec2 a_at;     // where on the sheet: 0..1 is the game's picture, y up
layout(location = 2) in vec4 a_fire;   // the fire's place in the noise, its time in seconds, its brightness, how much glow
layout(location = 3) in vec4 a_centre; // the flame's middle in eye space, and how far its light reaches; for the flame itself: how far it leans, and 4 times its height
layout(location = 0) out vec2 v_at;
layout(location = 1) flat out vec4 v_fire;
layout(location = 2) flat out vec4 v_centre;
void main() {
    float w = 1.0 / a_pos.w;
    gl_Position = vec4((a_pos.xy / p.target * 2.0 - 1.0) * w, clamp(a_pos.z / 65535.0, 0.0, 1.0) * w, w);
    v_at = a_at;
    v_fire = a_fire;
    v_centre = a_centre;
}
