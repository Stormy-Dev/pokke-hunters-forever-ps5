// What a flip's picture worked out, found again by the pictures in between (after shadow.glsl and ao.glsl): most of what they
// show was in it, at another place. `kept` holds the value (r, and a) and the distance from the eye (g, b) at every
// `down`-th pixel; `v` is the point in that flip's eye space, the flip's projection and viewport are in s.f0, f1 and f2. False
// where the flip showed something else there (it was hidden, outside the picture, or has moved): to be worked out anew.
bool kept_at(sampler2D kept, vec3 v, int down, out vec2 value) {
    float w = s.f0.w * v.z + s.f1.y;
    if (abs(w) < 1e-6) return false;
    vec2 ndc = v.xy * s.f0.xy / w, at = ((ndc * s.f2.xy + s.f2.zw) * s.dir.w - 0.5) / float(down);
    vec2 size = vec2(textureSize(kept, 0)), last = min(floor((min(s.size.zw, 2.0 * s.f2.zw) * s.dir.w - 1.0) / float(down)), size - 1.0);
    if (any(lessThan(at, vec2(0.0))) || any(greaterThan(at, last))) return false;
    vec2 corner = floor(at), f = at - corner, uv = (corner + 1.0) / size;
    vec4 g = textureGather(kept, uv, 1), b = textureGather(kept, uv, 2), q = (floor(g * 255.0 + 0.5) * 256.0 + floor(b * 255.0 + 0.5)) / 65535.0;
    float here = abs(v.z);
    vec4 weight = vec4((1.0 - f.x) * f.y, f.x * f.y, f.x * (1.0 - f.y), (1.0 - f.x) * (1.0 - f.y)) *
                  exp(-min(abs(q * q * kAoFar - here) / (0.01 * here + 2.0), vec4(30.0)));
    float all = dot(weight, vec4(1.0));
    if (all < 0.35) return false;
    value = vec2(dot(weight, textureGather(kept, uv, 0)), dot(weight, textureGather(kept, uv, 3))) / all;
    return true;
}
