#version 450
// A rectangle over the whole viewport (a triangle strip of four), for the shadows' factor and for applying it.
void main() {
    vec2 corner = vec2(float(gl_VertexIndex & 1), float((gl_VertexIndex >> 1) & 1));
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
