#version 450
#extension GL_GOOGLE_include_directive : require
// The GE's drawing for a see-through particle, softened where it meets the scene (VulkanBackend::soften).
#define SOFT
#include "draw.glsl"
