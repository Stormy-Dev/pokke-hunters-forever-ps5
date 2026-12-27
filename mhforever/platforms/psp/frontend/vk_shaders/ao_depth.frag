#version 450
#extension GL_GOOGLE_include_directive : require
// The scene's depth at the pixels the ambient occlusion is worked out at (ao.frag), in an image of their size: its samples
// lie far apart in the full one, each in another part of the memory, and that was most of what it cost.
#include "shadow.glsl"
layout(set = 1, binding = 0) uniform sampler2D u_depth;
layout(location = 0) out float o_depth;
void main() {
    o_depth = texelFetch(u_depth, min(ivec2(gl_FragCoord.xy) * s.ints.x, textureSize(u_depth, 0) - 1), 0).r;
}
