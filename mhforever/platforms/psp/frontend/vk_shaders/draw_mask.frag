#version 450
#extension GL_GOOGLE_include_directive : require
// How much a see-through effect covers, for the shadows' mask with frame interpolation (VulkanBackend::shadow_mask_effect): it fades out
// before the ground as draw_soft.frag shows it, or the shade came back in a straight line where the ground cuts the sheet off.
#define MASK
#include "draw.glsl"
