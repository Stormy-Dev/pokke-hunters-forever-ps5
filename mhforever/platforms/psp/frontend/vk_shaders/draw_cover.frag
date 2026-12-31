#version 450
#extension GL_GOOGLE_include_directive : require
// What is drawn over a flame (the display, text) takes its glow away, as far as it hides it, and the light of the game's effects
// glows itself (draw.glsl).
#define COVER
#include "draw.glsl"
