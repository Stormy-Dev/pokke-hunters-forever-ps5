// The game's fires drawn anew (vk_backend.cpp, fire.hpp): what the passes of them share. A fire is a sheet where the game drew
// its picture of a flame, larger than that; its light on what is around it is a rectangle over all it reaches.
layout(push_constant) uniform Fires {
    vec2 target;  // render target size in PSP pixels
    vec2 depth;   // viewport depth scale and centre
    vec4 proj;    // projection elements 10, 11, 14, 15
    vec4 vp;      // viewport: x and y scale over projection elements 0 and 5; x and y centre minus the screen offset
    vec4 pixels;  // PSP pixels per pixel of the target
} p;

float eye_z(float d) {
    float zn = (d * 65535.0 - p.depth.y) / p.depth.x;
    return (p.proj.z - zn * p.proj.w) / (zn * p.proj.y - p.proj.x);
}
