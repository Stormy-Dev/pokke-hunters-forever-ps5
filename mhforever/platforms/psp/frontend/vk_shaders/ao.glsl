// What the passes of the ambient occlusion share: the distance from the eye kept next to it, in two channels of 8 bits.
const float kAoFar = 65536.0;
vec2 pack_distance(float z) {
    float v = floor(clamp(sqrt(z / kAoFar), 0.0, 1.0) * 65535.0 + 0.5);
    return vec2(floor(v / 256.0), mod(v, 256.0)) / 255.0;
}
float unpack_distance(vec2 c) {
    vec2 b = floor(c * 255.0 + 0.5);
    float v = (b.x * 256.0 + b.y) / 65535.0;
    return v * v * kAoFar;
}
// How much a pixel at `there` counts for a surface expected at `here` (distances from the eye).
float same_surface(float there, float here) { return exp(-min(abs(there - here) / (0.02 * here + 2.0), 30.0)); }
