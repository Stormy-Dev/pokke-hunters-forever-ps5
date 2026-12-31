// Projected shadows (vk_backend.cpp, shadow_planner.hpp): what every pass of them reads, in one uniform block
// (ShadowUniforms in vk_backend.cpp), and the GE's depth back to eye space. The passes come from the OpenGL renderer's
// (kShadow* in gl_shaders.hpp); shadow_factor.frag and shadow_apply.frag have since been made steadier than those.
layout(std140, set = 0, binding = 0) uniform Shadow {
    vec4 center;        // the sun's box in eye space (xyz); w: the player's own map's half side (0: none)
    vec4 right;         // w: the most a surface is pushed away from the sun in a map, in depth
    vec4 up;            // w: the shadows' darkness
    vec4 dir;           // points to the sun; w: pixels of the target per PSP pixel
    vec4 half_side;     // the box's half sides (x, y, and z three times as deep); w: bias
    vec4 player_center; // the player's own small map, with the sun's box of the same axes; w: drop
    vec4 proj;          // projection elements 0, 5, 10, 11
    vec4 proj_z_vz;     // elements 14, 15; viewport depth scale and centre
    vec4 vp;            // viewport: x and y scale, x and y centre minus the screen offset
    vec4 size;          // the factor in pixels (xy); the target in PSP pixels (zw)
    vec4 rc0, rc1, rc2; // this picture's eye space to the map's (rows; in-between pictures); w: soft (rc0)
    vec4 t;
    vec4 f0, f1, f2, ft; // the eye space the facing triangles were worked out in to the map's; with ints.w 3 the kept flip's projection and viewport
    vec4 fog;           // the game's fog: end, scale, and how hard the shadows fade in it (0: not)
    ivec4 ints;         // pixels of the picture per pixel of the factor; the apply blur's step; the picture's pixels per pixel of the mask (0: none); clearing 1; 2: only where `tiles` says; 3: what the flip kept first; 4: to keep
    uvec4 tiles[8];     // a row of the map's 32 x 32 tiles in each number: where one of the two maps was drawn over the kept scenery
    // The characters' fields of the atlas (shadow_figures.hpp), which holds the player's map too, in its first quarter.
    ivec4 figures;      // how many of the following are used
    vec4 figure[9];     // where the field's centre lies from the box's, along right, up and dir; w: its half side
    vec4 figure_at[9];  // its corner in the atlas (0..1); how far the character reaches from its centre; the samples' radius in texels
} s;

float eye_z(float d) {
    float zn = (d * 65535.0 - s.proj_z_vz.w) / s.proj_z_vz.z;
    return (s.proj_z_vz.x - zn * s.proj_z_vz.y) / (zn * s.proj.w - s.proj.z);
}
