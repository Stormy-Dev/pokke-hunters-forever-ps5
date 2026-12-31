// Projected shadows as both GPU renderers draw them (docs/05-runtime-hle.md §6): built as test_shadows_gl (OpenGL) and
// test_shadows_vk (Vulkan, issue #216), the same checks. A made-up 3D scene goes through the GE as a game's would: a
// ground of many triangles and a box standing on it, seen from above at an angle, then a small 2D square (where the
// shadows are worked out). With the shadows on, the ground on the side of the box away from the sun is darker and the
// ground elsewhere keeps its colour; at every quality; darker with more darkness and gone at none; gone with whole map
// shadows off (the box is scenery, not a character) and with the shadows off. With Vulkan, the in-between pictures
// of frame interpolation keep the shadow too, also while the camera zooms. The targets are read back into VRAM (MHF_GL_READBACK, MHF_VK_READBACK).
// No game data. Runs off screen in CI (SDL's offscreen video driver, Mesa's llvmpipe and lavapipe); exits with code 77
// (CTest SKIP_RETURN_CODE) only when there is no OpenGL 3.3 or no Vulkan.

#include "check.hpp"
#include "ge.hpp"
#if defined(MHF_TEST_OPENGL)
#include "gl_backend.hpp"

#include <SDL3/SDL.h>
#else
#include "host/sdl_host.hpp"
#include "vk_backend.hpp"
#include "vk_view.hpp"
#endif

#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr int kSkipCode = 77;
#if defined(MHF_TEST_OPENGL)
constexpr const char *kSuite = "projected shadows OpenGL";
#else
constexpr const char *kSuite = "projected shadows Vulkan";
#endif
constexpr std::uint32_t kList = 0x08100000u;     // the display list
constexpr std::uint32_t kVertices = 0x08200000u; // its vertices
constexpr std::uint32_t kTexture = 0x08300000u;
constexpr std::uint32_t kGround = 0xFFA0A0A0u, kBox = 0xFF3050D0u, kMarker = 0xFF00FF00u, kSheet = 0x80FFFFFFu;

using Matrix43 = std::array<float, 12>; // column-major, as the GE holds it
using Matrix44 = std::array<float, 16>;

std::uint32_t float_command(std::uint32_t cmd, float value) { return (cmd << 24u) | (std::bit_cast<std::uint32_t>(value) >> 8u); }

// The camera: at 0, 1500, 2500 looking at the world's origin; a perspective of 60 degrees.
Matrix43 view_matrix() {
    const float eye[3] = {0.0f, 1500.0f, 2500.0f};
    float f[3] = {-eye[0], -eye[1], -eye[2]};
    const float lf = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (float &v : f) v /= lf;
    float s[3] = {f[1] * 0.0f - f[2] * 1.0f, f[2] * 0.0f - f[0] * 0.0f, f[0] * 1.0f - f[1] * 0.0f}; // f x up
    const float ls = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    for (float &v : s) v /= ls;
    const float u[3] = {s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0]};
    Matrix43 m{};
    for (int i = 0; i < 3; ++i) {
        m[static_cast<std::size_t>(3 * i)] = s[i];
        m[static_cast<std::size_t>(3 * i + 1)] = u[i];
        m[static_cast<std::size_t>(3 * i + 2)] = -f[i];
    }
    m[9] = -(s[0] * eye[0] + s[1] * eye[1] + s[2] * eye[2]);
    m[10] = -(u[0] * eye[0] + u[1] * eye[1] + u[2] * eye[2]);
    m[11] = f[0] * eye[0] + f[1] * eye[1] + f[2] * eye[2];
    return m;
}

// The lens: 1 / tan of half the field of view (60 degrees unless a test zooms).
const float kLens = 1.0f / std::tan(30.0f * 3.14159265f / 180.0f);

Matrix44 projection_matrix(float f = kLens) {
    const float n = 50.0f, far = 20000.0f, aspect = 480.0f / 272.0f;
    Matrix44 m{};
    m[0] = f / aspect;
    m[5] = f;
    m[10] = (far + n) / (n - far);
    m[11] = -1.0f;
    m[14] = 2.0f * far * n / (n - far);
    return m;
}

// Where a point of the world lands on the screen, as the GE places it.
void screen_of(const float world[3], float &x, float &y) {
    const Matrix43 v = view_matrix();
    const Matrix44 p = projection_matrix();
    float eye[3];
    for (int i = 0; i < 3; ++i) {
        eye[i] = v[static_cast<std::size_t>(i)] * world[0] + v[static_cast<std::size_t>(3 + i)] * world[1] +
                 v[static_cast<std::size_t>(6 + i)] * world[2] + v[static_cast<std::size_t>(9 + i)];
    }
    const float cx = p[0] * eye[0], cy = p[5] * eye[1], cw = -eye[2];
    x = cx / cw * 240.0f + 240.0f;
    y = cy / cw * -136.0f + 136.0f;
}

class Scene {
public:
    Scene(psprecomp::GuestMemory &memory, mhf::psp::gpu::Backend &backend) : memory_(memory), ge_(memory) { ge_.set_backend(&backend); }

    // The ground (16 x 16 squares of 200, grey) and the box on it (300 wide, 400 tall, at the origin), each with a world
    // matrix of its own, after a clear of the colour and the depth; then a small 2D square at `marker_x`, 4 high.
    void picture(float marker_x = 470.0f) {
        list_.clear();
        vertices_.clear();
        put(0x9Cu << 24u);                          // framebuffer at VRAM 0
        put((0x9Du << 24u) | 512u);                 // a row of 512
        put((0xD2u << 24u) | 3u);                   // 8888
        put(0xD4u << 24u);                          // scissor from 0,0
        put((0xD5u << 24u) | 479u | (271u << 10u)); // to 479,271
        put(0x1Eu << 24u);                          // untextured
        put(0x21u << 24u);                          // not blended
        put(0x22u << 24u);                          // no alpha test
        // The clear: colour black and depth the farthest, a 2D sprite over the whole screen.
        put((0xD3u << 24u) | 1u | 0x100u | 0x200u | 0x400u);
        put((0x12u << 24u) | (1u << 23u) | (7u << 2u) | (2u << 7u)); // through, 8888 colour, 16-bit position
        {
            const std::uint32_t at = vertex_bytes();
            for (const std::array<std::int16_t, 2> corner : {std::array<std::int16_t, 2>{0, 0}, std::array<std::int16_t, 2>{480, 272}}) {
                put_vertex16(0xFF000000u, corner[0], corner[1], -1);
            }
            draw(at, 6u, 2u); // sprites
        }
        put(0xD3u << 24u);
        // The 3D.
        put((0x12u << 24u) | (7u << 2u) | (3u << 7u)); // 8888 colour, float position
        put(float_command(0x42u, 240.0f));
        put(float_command(0x43u, -136.0f));
        put(float_command(0x44u, 32767.5f));
        put(float_command(0x45u, 2048.0f));
        put(float_command(0x46u, 2048.0f));
        put(float_command(0x47u, 32767.5f));
        put((0x4Cu << 24u) | ((2048u - 240u) * 16u));
        put((0x4Du << 24u) | ((2048u - 136u) * 16u));
        put((0xD6u << 24u) | 0u);      // min z
        put((0xD7u << 24u) | 0xFFFFu); // max z
        put((0x23u << 24u) | 1u);      // depth test
        put((0xDEu << 24u) | 5u);      // less or equal
        put(0xE7u << 24u);             // depth written
        put(0x3Eu << 24u);
        for (const float v : projection_matrix(lens_)) put(float_command(0x3Fu, v));
        put(0x3Cu << 24u);
        for (const float v : view_matrix()) put(float_command(0x3Du, v));
        world({1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0});
        {
            const std::uint32_t at = vertex_bytes();
            for (int gz = 0; gz < 16; ++gz) {
                for (int gx = 0; gx < 16; ++gx) {
                    const float x0 = -1600.0f + 200.0f * static_cast<float>(gx), z0 = -1600.0f + 200.0f * static_cast<float>(gz);
                    const float x1 = x0 + 200.0f, z1 = z0 + 200.0f;
                    quad(kGround, {x0, 0, z1}, {x1, 0, z1}, {x1, 0, z0}, {x0, 0, z0});
                }
            }
            draw(at, 3u, 16u * 16u * 6u);
        }
        world({1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0.5f, 0});
        {
            const std::uint32_t at = vertex_bytes();
            box(kBox, 150.0f, 400.0f);
            draw(at, 3u, 36u);
        }
        if (passing_) { // something small in front of the see-through sheet (set_passing)
            world({1, 0, 0, 0, 1, 0, 0, 0, 1, passing_x_, 90.0f, 110.0f});
            const std::uint32_t at = vertex_bytes();
            box(kBox, 25.0f, 60.0f);
            draw(at, 3u, 36u);
        }
        if (figures_) {
            // Characters (skinned, one bone that leaves them as they are): the hunter, with the most triangles, and another.
            put(0x2Au << 24u);
            for (const float v : {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f}) put(float_command(0x2Bu, v));
            put((0x12u << 24u) | (7u << 2u) | (3u << 7u) | (1u << 9u)); // and an 8-bit weight
            for (const int who : {0, 1, 2}) {
                if (who == 2 && !second_) continue;
                const float wide = who == 0 ? 40.0f : figure_wide_, tall = who == 0 ? 170.0f : figure_tall_;
                world({1, 0, 0, 0, 1, 0, 0, 0, 1, who == 0 ? 800.0f : who == 1 ? figure_x_ : second_x_, 0.0f, who == 0 ? 200.0f : who == 1 ? kFigureZ : second_z_});
                const std::uint32_t at = vertex_bytes();
                weighted_ = true;
                const int rounds = who == 0 ? 3 : 1;
                for (int i = 0; i < rounds; ++i) box(kBox, wide, tall);
                weighted_ = false;
                draw(at, 3u, static_cast<std::uint32_t>(rounds) * 36u);
            }
            put((0x12u << 24u) | (7u << 2u) | (3u << 7u));
        }
        if (effect_) {
            // A see-through sheet (white, half its alpha) hanging 60 over the ground, between the camera and the box's shadow,
            // blended without writing the depth: the shadows' mask keeps the shade of the ground behind it from showing through.
            world({1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0});
            put((0x21u << 24u) | 1u);      // blended
            put((0xDFu << 24u) | 0x32u);   // source alpha, one minus source alpha
            put((0xE7u << 24u) | 1u);      // depth not written
            const std::uint32_t at = vertex_bytes();
            quad(kSheet, {-400.0f, 60.0f, 200.0f}, {-180.0f, 60.0f, 200.0f}, {-180.0f, 60.0f, 0.0f}, {-400.0f, 60.0f, 0.0f});
            draw(at, 3u, 6u);
            put(0x21u << 24u);
            put(0xE7u << 24u);
        }
        if (dust_) { // dust (kSheet's grey, half its alpha) upright before the box's front and the ground at its foot, 100 away
            world({1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0});
            put((0x21u << 24u) | 1u);
            put((0xDFu << 24u) | 0x32u);
            put((0xE7u << 24u) | 1u);
            const std::uint32_t at = vertex_bytes();
            quad(kSheet, {-140.0f, 20.0f, 250.0f}, {140.0f, 20.0f, 250.0f}, {140.0f, 300.0f, 250.0f}, {-140.0f, 300.0f, 250.0f});
            draw(at, 3u, 6u);
            put(0x21u << 24u);
            put(0xE7u << 24u);
        }
        if (glow_) {
            // Light thrown up from the shaded ground: a textured sheet that faces the camera and goes into the ground, added to the picture.
            const std::array<std::uint32_t, 64> white = [] { std::array<std::uint32_t, 64> t{}; t.fill(0xFFFFFFFFu); return t; }();
            std::memcpy(memory_.raw_pointer(kTexture, sizeof white), white.data(), sizeof white);
            world({1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0});
            put((0x1Eu << 24u) | 1u);
            put((0xA0u << 24u) | (kTexture & 0xFFFFFFu));
            put((0xA8u << 24u) | ((kTexture >> 8u) & 0xFF0000u) | 8u);
            put((0xB8u << 24u) | 3u | (3u << 8u)); // 8 x 8
            put((0xC3u << 24u) | 3u);              // 8888
            put(0xC2u << 24u);
            put((0xC9u << 24u) | 0x100u); // modulate, with the alpha
            put((0x12u << 24u) | 3u | (7u << 2u) | (3u << 7u));
            put((0x21u << 24u) | 1u);
            put((0xE1u << 24u) | 0xFFFFFFu);
            put((0xDFu << 24u) | 0xA2u); // source alpha, one
            put((0xE7u << 24u) | 1u);
            const Matrix43 v = view_matrix();
            const auto at_sheet = [&](float right, float up) {
                return std::array<float, 3>{-290.0f + right * v[0] + up * v[1], 10.0f + right * v[3] + up * v[4], 100.0f + right * v[6] + up * v[7]};
            };
            const std::uint32_t at = vertex_bytes();
            textured_ = true;
            quad(0xFF606060u, at_sheet(-100, -100), at_sheet(100, -100), at_sheet(100, 100), at_sheet(-100, 100));
            textured_ = false;
            draw(at, 3u, 6u);
            put(0x1Eu << 24u);
            put(0x21u << 24u);
            put(0xE7u << 24u);
        }
        // The 2D over it.
        put(0x23u << 24u);
        put((0x12u << 24u) | (1u << 23u) | (7u << 2u) | (2u << 7u));
        {
            const std::uint32_t at = vertex_bytes();
            put_vertex16(kMarker, static_cast<std::int16_t>(marker_x), 2, 0);
            put_vertex16(kMarker, static_cast<std::int16_t>(marker_x + 8.0f), 6, 0);
            draw(at, 6u, 2u);
        }
        put(0x0Cu << 24u); // END
        std::memcpy(memory_.raw_pointer(kVertices, vertices_.size()), vertices_.data(), vertices_.size());
        std::memcpy(memory_.raw_pointer(kList, list_.size() * 4u), list_.data(), list_.size() * 4u);
        ge_.run(kList, 0, {});
    }
    void set_effect(bool on) { effect_ = on; }
    void set_dust(bool on) { dust_ = on; }
    void set_glow(bool on) { glow_ = on; }
    void set_figures(bool on, float x = 0.0f) {
        figures_ = on;
        figure_x_ = x;
    }
    void set_second_figure(float x, float z) { second_ = true, second_x_ = x, second_z_ = z; } // as big as the other
    void set_figure_size(float wide, float tall) { figure_wide_ = wide, figure_tall_ = tall; }
    void set_passing(float x) {
        passing_ = true;
        passing_x_ = x;
    }
    static constexpr float kFigureZ = 1400.0f;
    void set_lens(float lens) { lens_ = lens; }
    [[nodiscard]] std::uint32_t vram(std::uint32_t x, std::uint32_t y) const {
        std::uint32_t c = 0;
        std::memcpy(&c, memory_.raw_pointer(psprecomp::GuestMemory::kVramPhysicalBase + (y * 512u + x) * 4u, 4), 4);
        return c;
    }
    // Writes what was read back as a picture (MHF_TEST_SHADOW_DUMP=<folder>, for looking at it).
    void dump(const std::string &name) const {
        const char *folder = std::getenv("MHF_TEST_SHADOW_DUMP");
        if (folder == nullptr) return;
        const std::string path = std::string(folder) + "/" + name + ".ppm";
        if (std::FILE *f = std::fopen(path.c_str(), "wb")) {
            std::fprintf(f, "P6\n480 272\n255\n");
            for (std::uint32_t y = 0; y < 272; ++y) {
                for (std::uint32_t x = 0; x < 480; ++x) {
                    const std::uint32_t c = vram(x, y);
                    const unsigned char rgb[3] = {static_cast<unsigned char>(c), static_cast<unsigned char>(c >> 8u),
                                                  static_cast<unsigned char>(c >> 16u)};
                    std::fwrite(rgb, 1, 3, f);
                }
            }
            std::fclose(f);
        }
    }

private:
    void put(std::uint32_t word) { list_.push_back(word); }
    [[nodiscard]] std::uint32_t vertex_bytes() const { return static_cast<std::uint32_t>(vertices_.size()); }
    void bytes(const void *p, std::size_t n) {
        const auto *b = static_cast<const std::uint8_t *>(p);
        vertices_.insert(vertices_.end(), b, b + n);
    }
    void put_vertex16(std::uint32_t colour, std::int16_t x, std::int16_t y, std::int16_t z) {
        bytes(&colour, 4);
        const std::uint16_t z16 = static_cast<std::uint16_t>(z);
        bytes(&x, 2);
        bytes(&y, 2);
        bytes(&z16, 2);
        const std::uint16_t pad = 0;
        bytes(&pad, 2);
    }
    void box(std::uint32_t colour, float a, float h) { // 2a wide, h tall
        quad(colour, {-a, 0, a}, {a, 0, a}, {a, h, a}, {-a, h, a});     // front
        quad(colour, {a, 0, -a}, {-a, 0, -a}, {-a, h, -a}, {a, h, -a}); // back
        quad(colour, {a, 0, a}, {a, 0, -a}, {a, h, -a}, {a, h, a});     // right
        quad(colour, {-a, 0, -a}, {-a, 0, a}, {-a, h, a}, {-a, h, -a}); // left
        quad(colour, {-a, h, a}, {a, h, a}, {a, h, -a}, {-a, h, -a});   // top
        quad(colour, {-a, 0, -a}, {a, 0, -a}, {a, 0, a}, {-a, 0, a});   // bottom
    }
    void put_vertex(std::uint32_t colour, const std::array<float, 3> &p) {
        if (weighted_) {
            const std::uint32_t weight = 0x80u; // 1, and three bytes up to the colour
            bytes(&weight, 4);
        }
        if (textured_) {
            const float uv[2] = {0.5f, 0.5f};
            bytes(uv, 8);
        }
        bytes(&colour, 4);
        bytes(p.data(), 12);
    }
    void quad(std::uint32_t colour, const std::array<float, 3> &a, const std::array<float, 3> &b, const std::array<float, 3> &c,
              const std::array<float, 3> &d) {
        for (const auto *p : {&a, &b, &c, &a, &c, &d}) put_vertex(colour, *p);
    }
    void world(const Matrix43 &m) {
        put(0x3Au << 24u);
        for (const float v : m) put(float_command(0x3Bu, v));
    }
    void draw(std::uint32_t at, std::uint32_t type, std::uint32_t count) {
        const std::uint32_t address = kVertices + at;
        put((0x10u << 24u) | ((address >> 8u) & 0x0F0000u)); // BASE
        put((0x01u << 24u) | (address & 0xFFFFFFu));         // VADDR
        put((0x04u << 24u) | (type << 16u) | count);         // PRIM
    }

    psprecomp::GuestMemory &memory_;
    mhf::psp::gpu::Ge ge_;
    float second_x_{}, second_z_{};
    bool second_{}, effect_{}, dust_{}, figures_{}, weighted_{}, passing_{};
    bool glow_{}, textured_{};
    float figure_x_{}, passing_x_{};
    float figure_wide_ = 40.0f, figure_tall_ = 170.0f;
    float lens_ = kLens;
    std::vector<std::uint32_t> list_;
    std::vector<std::uint8_t> vertices_;
};

int grey(std::uint32_t c) { return static_cast<int>(c & 0xFFu); }

// Points on the ground: in the box's shadow (the sun stands over the right of the picture), and in the sun.
struct Probes {
    std::uint32_t shade[2]{}, sun[2]{}, far_side[2]{};
};
Probes probes() {
    Probes p;
    float x = 0, y = 0;
    const float shade[3] = {-300.0f, 0.0f, 0.0f}, sun[3] = {450.0f, 0.0f, 0.0f}, far_side[3] = {-300.0f, 0.0f, 700.0f};
    screen_of(shade, x, y);
    p.shade[0] = static_cast<std::uint32_t>(x);
    p.shade[1] = static_cast<std::uint32_t>(y);
    screen_of(sun, x, y);
    p.sun[0] = static_cast<std::uint32_t>(x);
    p.sun[1] = static_cast<std::uint32_t>(y);
    screen_of(far_side, x, y);
    p.far_side[0] = static_cast<std::uint32_t>(x);
    p.far_side[1] = static_cast<std::uint32_t>(y);
    return p;
}

using MakeBackend = std::function<std::unique_ptr<mhf::psp::gpu::Backend>(psprecomp::GuestMemory &, mhf::psp::LiveSettings &)>;

void exercise(const MakeBackend &make_backend) {
    using namespace mhf::psp;
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    LiveSettings live;
    auto backend = make_backend(memory, live);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    const Probes at = probes();
    const auto flip = [&] { backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3); };
    // The ground's grey at a probe once the picture was drawn (and read back at the end of the list).
    const auto draw = [&](const char *name) {
        scene.picture();
        backend->flush();
        scene.dump(name);
        const int shade = grey(scene.vram(at.shade[0], at.shade[1])), sun = grey(scene.vram(at.sun[0], at.sun[1]));
        const int far_side = grey(scene.vram(at.far_side[0], at.far_side[1]));
        std::printf("%s: shade %d, sun %d, far side %d\n", name, shade, sun, far_side);
        flip();
        return std::array<int, 3>{shade, sun, far_side};
    };

    // Off: the ground has its own grey everywhere.
    auto off = draw("off");
    MHF_CHECK(off[0] == grey(kGround) && off[1] == grey(kGround) && off[2] == grey(kGround));

    // Turned on under a see-through effect: the first shadow of the run comes from the effect's mask, which makes the maps
    // (outside the scene's render pass: Vulkan may not clear inside one).
    scene.set_effect(true);
    live.shadow = true;
    auto first = draw("effect_first");
    first = draw("effect_first");
    first = draw("effect_first");
    MHF_CHECK(first[0] >= 150 && first[0] <= 185);
    scene.set_effect(false);

    // On: the box's shadow on the ground behind it, away from the sun; the rest of the ground as it was. At each quality.
    for (int quality = 0; quality <= 2; ++quality) {
        live.shadow_quality = quality;
        const std::string name = "on_quality_" + std::to_string(quality);
        // From the third picture at a new quality on (the maps are made again at the first, the scenery's own map at the next).
        auto on = draw(name.c_str());
        on = draw(name.c_str());
        on = draw(name.c_str());
        MHF_CHECK(on[0] < grey(kGround) - 30);
        MHF_CHECK(on[1] >= grey(kGround) - 2 && on[2] >= grey(kGround) - 2);
    }
    // Four pictures in the window: the maps one size smaller, the shade where it was. And back.
    for (const int views : {4, 1}) {
        live.views = views;
        const std::string name = "on_views_" + std::to_string(views);
        auto on = draw(name.c_str());
        on = draw(name.c_str());
        on = draw(name.c_str());
        MHF_CHECK(on[0] < grey(kGround) - 30);
        MHF_CHECK(on[1] >= grey(kGround) - 2 && on[2] >= grey(kGround) - 2);
    }
    live.shadow_quality = 0;
    const auto usual = draw("darkness_50");

    // Darker with more darkness, none at all with none.
    live.shadow_strength = 1.0f;
    auto darkest = draw("darkness_100");
    MHF_CHECK(darkest[0] < usual[0] - 10);
    live.shadow_strength = 0.0f;
    auto none = draw("darkness_0");
    MHF_CHECK(none[0] == grey(kGround));
    live.shadow_strength = 0.5f;

    // Whole map shadows off: only characters cast, and the box is not one.
    live.shadow_whole_map = false;
    auto characters = draw("whole_map_off");
    characters = draw("whole_map_off");
    MHF_CHECK(characters[0] == grey(kGround) && characters[1] == grey(kGround));
    live.shadow_whole_map = true;
    auto again = draw("whole_map_on");
    MHF_CHECK(again[0] < grey(kGround) - 30);

    // A see-through effect over the shadow: it keeps its own colour (the ground under it is shaded, the sheet is not), as far as
    // it covers. Without the mask the shade would show through it: the sheet over the ground is 207 there, 124 shaded through.
    scene.set_effect(true);
    auto veiled = draw("effect");
    veiled = draw("effect");
    MHF_CHECK(veiled[0] >= 150 && veiled[0] <= 185);
    live.shadow = false;
    const auto sheet = draw("effect_off");
    MHF_CHECK(sheet[0] >= 200 && sheet[0] <= 215);
    live.shadow = true;
    scene.set_effect(false);

    // At twice the PSP's resolution the shade is worked out at half of it each way, and brought up by depth.
    live.scale = 2;
    auto sharp = draw("scale_2");
    sharp = draw("scale_2");
    sharp = draw("scale_2");
    MHF_CHECK(sharp[0] < grey(kGround) - 30);
    MHF_CHECK(sharp[1] >= grey(kGround) - 2 && sharp[2] >= grey(kGround) - 2);

    // Off again: gone.
    live.shadow = false;
    off = draw("off_again");
    MHF_CHECK(off[0] == grey(kGround) && off[1] == grey(kGround) && off[2] == grey(kGround));
}

} // namespace

#if defined(MHF_TEST_OPENGL)

int main() {
    // The targets go back into VRAM after every list.
#if defined(_WIN32)
    _putenv_s("MHF_GL_READBACK", "1");
    _putenv_s("MHF_SHADOW_PAUSE_MS", "60000"); // a slow picture is no load
#else
    setenv("MHF_GL_READBACK", "1", 1);
    setenv("MHF_SHADOW_PAUSE_MS", "60000", 1); // a slow picture is no load
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("SDL video unavailable: %s\n", SDL_GetError());
        return kSkipCode;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window *window = SDL_CreateWindow("test_shadows_gl", 480, 272, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (window == nullptr) {
        std::printf("OpenGL window unavailable: %s\n", SDL_GetError());
        SDL_Quit();
        return kSkipCode;
    }
    bool started = true;
    exercise([&](psprecomp::GuestMemory &memory, mhf::psp::LiveSettings &live) {
        auto backend = mhf::psp::make_gl_backend(window, 1, memory, mhf::psp::TextureFilter::Auto, nullptr, 30, &live);
        started = backend != nullptr;
        return backend;
    });
    SDL_DestroyWindow(window);
    SDL_Quit();
    if (!started) {
        std::printf("no OpenGL 3.3: skipped\n");
        return kSkipCode;
    }
    return mhf::test::finish(kSuite);
}

#else

namespace {

// Frame interpolation at 60 fps into a view of the PSP's size: the 2D square moves 10 pixels to and fro from flip to
// flip, so a picture with it halfway (its left edge at 465) is one made in between. Those keep the shadow.
void check_between(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, nullptr, &live, 60);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    const Probes at = probes();
    int between = 0, shaded = 0;
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    for (int i = 0; i < 10; ++i) {
        scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        bool looked = false;
        while (backend->next_wakeup()) {
            backend->tick();
            if (!looked && view->read(picture, w, h) && w == 480u && h == 272u) {
                looked = true;
                const auto pixel = [&](std::uint32_t x, std::uint32_t y) { return picture[y * w + x] | 0xFF000000u; };
                if (pixel(464, 4) == 0xFF000000u && pixel(466, 4) == kMarker) {
                    ++between;
                    const int shade = grey(pixel(at.shade[0], at.shade[1])), sun = grey(pixel(at.sun[0], at.sun[1]));
                    if (shade < grey(kGround) - 30 && sun >= grey(kGround) - 2) ++shaded;
                    else std::printf("an in-between picture: shade %d, sun %d\n", shade, sun);
                }
            }
        }
    }
    std::printf("in-between pictures looked at: %d, with the shadow: %d\n", between, shaded);
    MHF_CHECK(between > 0);
    MHF_CHECK(shaded == between);
}

// Something solid passes in front of a see-through sheet that hangs over shaded ground: where it stood at the flip, an in-between
// picture shows the sheet as light as beside it (the effects' mask is the flip's: a hole in it was a dark copy of the thing).
void check_passing(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, nullptr, &live, 120);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    scene.set_effect(true);
    // The part of the picture looked at: the sheet over the box's shadow, in from its edges.
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    const float far_left[3] = {-340.0f, 60.0f, 50.0f}, near_right[3] = {-210.0f, 60.0f, 150.0f};
    screen_of(far_left, x0, y0);
    screen_of(near_right, x1, y1);
    int pictures = 0, seen = 0, most = 0;
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    for (int i = 0; i < 12; ++i) {
        scene.set_passing(i % 2 == 0 ? -330.0f : -210.0f);
        scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        while (backend->next_wakeup()) {
            backend->tick();
            if (i < 4 || !view->read(picture, w, h) || w != 480u || h != 272u) continue;
            int dark = 0, solid = 0;
            for (auto y = static_cast<std::uint32_t>(y0); y < static_cast<std::uint32_t>(y1); ++y) {
                for (auto x = static_cast<std::uint32_t>(x0); x < static_cast<std::uint32_t>(x1); ++x) {
                    const std::uint32_t c = picture[y * w + x];
                    if (grey(c) > static_cast<int>((c >> 8u) & 0xFFu) + 20) ++solid;
                    else if (grey(c) < 140) ++dark;
                }
            }
            ++pictures;
            if (solid > 0) ++seen;
            most = std::max(most, dark);
        }
    }
    std::printf("something passing a see-through sheet: %d pictures, seen in %d, dark pixels at most %d\n", pictures, seen, most);
    MHF_CHECK(pictures > 0 && seen > 0);
    MHF_CHECK(most == 0);
}

// Light (or a cloud) that goes into shaded ground: it fades out before the ground, and so must what it takes of the shade. That ended where the
// ground cuts the sheet off, in a straight line.
void check_ground_line(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 1920, 1088);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    auto backend = make_vulkan_backend(context, view.get(), 4, memory, TextureFilter::Auto, nullptr, &live, 120);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    scene.set_glow(true);
    constexpr float kNear = 8.0f; // looked at closely: the fading is some thirty rows high
    scene.set_lens(kLens * kNear);
    const float middle[3] = {-290.0f, 0.0f, 100.0f};
    float mx = 0, my = 0;
    screen_of(middle, mx, my);
    mx = 240.0f + (mx - 240.0f) * kNear;
    my = 136.0f + (my - 136.0f) * kNear;
    int pictures = 0, most = 0, lit = 0;
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    for (int i = 0; i < 8; ++i) {
        scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        while (backend->next_wakeup()) {
            backend->tick();
            if (i < 4 || !view->read(picture, w, h) || w != 1920u || h != 1088u) continue;
            ++pictures;
            const auto x = static_cast<std::uint32_t>(mx * 4.0f), y = static_cast<std::uint32_t>(my * 4.0f);
            const int above = grey(picture[(y - 60u) * w + x]), below = grey(picture[(y + 120u) * w + x]);
            lit = std::max(lit, above - below);
            for (std::uint32_t r = y - 60u; r < y + 120u; ++r) most = std::max(most, std::abs(grey(picture[r * w + x]) - grey(picture[(r + 1u) * w + x])));
        }
    }
    if (std::getenv("MHF_TEST_ROWS") != nullptr) {
        for (std::uint32_t r = 0; r < 200u; r += 4u) std::printf("%d ", grey(picture[(static_cast<std::uint32_t>(my * 4.0f) - 60u + r) * w + static_cast<std::uint32_t>(mx * 4.0f)]));
        std::printf("\n");
    }
    std::printf("light going into shaded ground: %d pictures, %d lighter, at most %d from row to row\n", pictures, lit, most);
    MHF_CHECK(pictures > 0 && lit > 25);
    MHF_CHECK(most <= 8);
}

// A camera that zooms (talking to someone, the game narrows its lens from flip to flip): the in-between pictures blend
// the lens, and their shadows must lie where a picture drawn with that lens has them. Each in-between picture caught is
// compared with one drawn at once with its lens (found from the 2D square, which moves with the same blend), pixel by
// pixel of the ground: shaded or not.
void check_zoom(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, nullptr, &live, 60);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    const float wide = kLens, narrow = kLens * 1.6f;
    struct Caught {
        std::vector<std::uint32_t> picture;
        float lens;
    };
    std::vector<Caught> caught;
    {
        Scene scene(memory, *backend);
        std::vector<std::uint32_t> picture;
        std::uint32_t w = 0, h = 0;
        for (int i = 0; i < 12; ++i) {
            const bool even = i % 2 == 0;
            scene.set_lens(even ? wide : narrow);
            scene.picture(even ? 460.0f : 470.0f);
            backend->flush();
            backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            bool looked = false;
            while (backend->next_wakeup()) {
                backend->tick();
                if (i >= 2 && !looked && view->read(picture, w, h) && w == 480u && h == 272u) {
                    looked = true;
                    int edge = -1;
                    for (int x = 455; x < 480 && edge < 0; ++x) {
                        if ((picture[4u * w + static_cast<std::uint32_t>(x)] | 0xFF000000u) == kMarker) edge = x;
                    }
                    const float from = even ? 470.0f : 460.0f, to = even ? 460.0f : 470.0f;
                    const float t = (static_cast<float>(edge) - from) / (to - from);
                    if (edge >= 0 && t > 0.2f && t < 0.8f) {
                        const float lens_from = even ? narrow : wide, lens_to = even ? wide : narrow;
                        caught.push_back({picture, lens_from + (lens_to - lens_from) * t});
                    }
                }
            }
        }
    }
    std::printf("zoom: in-between pictures caught: %zu\n", caught.size());
    MHF_CHECK(!caught.empty());
    // The same scene drawn at once with each one's lens, without in-between pictures.
    LiveSettings live_flat;
    live_flat.shadow = true;
    auto flat = make_vulkan_backend(context, nullptr, 1, memory, TextureFilter::Auto, nullptr, &live_flat);
    MHF_CHECK(flat != nullptr);
    if (!flat) return;
    Scene scene(memory, *flat);
    const int ground = grey(kGround);
    const auto is_ground = [](std::uint32_t c) {
        const std::uint32_t r = c & 0xFFu, g = (c >> 8u) & 0xFFu, b = (c >> 16u) & 0xFFu;
        return r == g && g == b && r > 0u; // grey: not the box, the marker or the black around the ground
    };
    for (const Caught &c : caught) {
        scene.set_lens(c.lens);
        for (int k = 0; k < 2; ++k) { // the second time with the first's shadow maps settled
            scene.picture();
            flat->flush();
            flat->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        }
        int compared = 0, differ = 0;
        for (std::uint32_t y = 20; y < 272; ++y) {
            for (std::uint32_t x = 0; x < 480; ++x) {
                const std::uint32_t a = c.picture[y * 480u + x] | 0xFF000000u, b = scene.vram(x, y) | 0xFF000000u;
                if (!is_ground(a) || !is_ground(b)) continue;
                ++compared;
                if ((grey(a) < ground - 30) != (grey(b) < ground - 30)) ++differ;
            }
        }
        std::printf("zoom: lens %.3f, ground pixels %d, shaded differently %d\n", c.lens, compared, differ);
        MHF_CHECK(compared > 10000);
        MHF_CHECK(differ * 100 < compared); // under 1 %: the shadow's edges only
    }
}

// A character that is not the hunter (shadow_figures.hpp): its shadow is as dark with a small map of its own as in the big map
// alone, and sharper; it never gets lighter or darker while it goes from one to the other, nor when it moves, and the
// in-between pictures have it between the flips.
void check_figures(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    constexpr std::uint32_t kW = 1920, kH = 1088;
    auto view = vk::ViewTarget::create(context, kW, kH);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    live.shadow_quality = 0;
    live.ambient_occlusion = false; // it would count as the shadow's edge
    auto backend = make_vulkan_backend(context, view.get(), 4, memory, TextureFilter::Auto, nullptr, &live, 60);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    const auto fields = [](bool on) {
#if defined(_WIN32)
        _putenv_s("MHF_SHADOW_FIGURES", on ? "1" : "0");
#else
        setenv("MHF_SHADOW_FIGURES", on ? "1" : "0", 1);
#endif
    };
    // The ground around the character's shadow, which falls to the left: how dark at the darkest, how many pixels are about as
    // dark as that, how many lie at the edge between, and where the shadow is across.
    struct Seen {
        int core = 255, dark = 0, edge = 0;
        double x = 0.0;
    };
    const auto look = [&](float from, float to) {
        Seen seen;
        MHF_CHECK(view->read(picture, w, h) && w == kW && h == kH);
        if (picture.size() != std::size_t{kW} * kH) return seen;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        const float a[3] = {from, 0.0f, Scene::kFigureZ - 130.0f}, b[3] = {to, 0.0f, Scene::kFigureZ + 130.0f};
        screen_of(a, x0, y0);
        screen_of(b, x1, y1);
        const auto at = [](float v, std::uint32_t most) { return std::min(static_cast<std::uint32_t>(std::max(v, 0.0f) * 4.0f), most - 1u); };
        std::vector<std::pair<std::uint32_t, int>> ground;
        for (std::uint32_t y = at(y0, kH); y < at(y1, kH); ++y) {
            for (std::uint32_t x = at(x0, kW); x < at(x1, kW); ++x) {
                const std::uint32_t c = picture[y * w + x];
                if ((c & 0xFFu) != (c >> 8u & 0xFFu) || (c & 0xFFu) != (c >> 16u & 0xFFu)) continue; // not the ground
                ground.emplace_back(x, grey(c));
                seen.core = std::min(seen.core, grey(c));
            }
        }
        const int light = grey(kGround), step = std::max((light - seen.core) / 6, 1);
        for (const auto &[x, g] : ground) {
            if (g <= seen.core + step) ++seen.dark;
            else if (g < light - step) ++seen.edge;
            seen.x += g < light - step ? static_cast<double>(x) : 0.0;
        }
        seen.x /= std::max(seen.dark + seen.edge, 1);
        return seen;
    };
    std::vector<Seen> all; // every picture of a stretch
    float from = -260.0f, to = 60.0f;
    const auto flips = [&](int n, float x0, float x1) {
        all.clear();
        for (int i = 0; i < n; ++i) {
            scene.set_figures(true, i % 2 == 0 ? x0 : x1);
            scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
            backend->flush();
            backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            while (backend->next_wakeup()) {
                backend->tick();
                all.push_back(look(from, to));
            }
        }
    };
    const auto save = [&](const char *name) { // MHF_TEST_SHADOW_DUMP=<folder>, for looking at it
        const char *folder = std::getenv("MHF_TEST_SHADOW_DUMP");
        if (folder == nullptr) return;
        if (std::FILE *f = std::fopen((std::string(folder) + "/" + name + ".ppm").c_str(), "wb")) {
            std::fprintf(f, "P6\n%u %u\n255\n", w, h);
            for (const std::uint32_t c : picture) {
                const unsigned char rgb[3] = {static_cast<unsigned char>(c), static_cast<unsigned char>(c >> 8u), static_cast<unsigned char>(c >> 16u)};
                std::fwrite(rgb, 1, 3, f);
            }
            std::fclose(f);
        }
    };
    const auto tell = [](const char *name, const Seen &s) { std::printf("%s: core %d, dark %d, edge %d, at %.1f\n", name, s.core, s.dark, s.edge, s.x); };
    fields(false);
    flips(8, 0.0f, 0.0f);
    const Seen big = all.back();
    tell("character, big map", big);
    save("figure_big_map");
    MHF_CHECK(big.core < grey(kGround) - 30 && big.dark > 100);
    // It gets a field: from as soft as it was to sharp, and as dark in every picture.
    fields(true);
    flips(20, 0.0f, 0.0f);
    int lightest = 0, darkest = 255;
    for (const Seen &s : all) lightest = std::max(lightest, s.core), darkest = std::min(darkest, s.core);
    const Seen fine = all.back();
    tell("character, first picture with a field", all.front());
    tell("character, its own field", fine);
    save("figure_own_field");
    std::printf("on its way: the core %d to %d\n", darkest, lightest);
    MHF_CHECK(lightest <= big.core + 6 && darkest >= big.core - 6); // never gone, never twice as dark
    MHF_CHECK(fine.edge * 10 < big.edge * 6);
    MHF_CHECK(all.front().edge * 10 > fine.edge * 13);
    // It moves to and fro: each in-between picture has it in one place between the two, as dark and as sharp.
    from = -320.0f, to = 120.0f;
    flips(8, -50.0f, 50.0f);
    const Seen right = all.back();
    double least = 1e9, most = 0.0;
    int soft = 0;
    for (std::size_t i = all.size() / 2; i < all.size(); ++i) {
        least = std::min(least, all[i].x), most = std::max(most, all[i].x);
        MHF_CHECK(all[i].core <= big.core + 6 && all[i].core >= big.core - 6);
        soft += all[i].edge * 10 > fine.edge * 15 ? 1 : 0;
    }
    int halfway = 0;
    for (std::size_t i = all.size() / 2; i < all.size(); ++i) halfway += all[i].x > least + 0.3 * (most - least) && all[i].x < least + 0.7 * (most - least) ? 1 : 0;
    std::printf("character moving: from %.1f to %.1f, last at %.1f, %d pictures halfway, %d soft\n", least, most, right.x, halfway, soft);
    MHF_CHECK(most - least > 20.0 && halfway > 0 && soft == 0);
#if defined(_WIN32)
    _putenv_s("MHF_SHADOW_FIGURES", "");
#else
    unsetenv("MHF_SHADOW_FIGURES");
#endif
}

// The ambient occlusion under dust: it is the ground's, so the dust before it takes off as much as it covers (half). It was
// multiplied over the dust whole, and the shade under an overhang hung in the desert's dust as a dark streak.
void check_dust(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    LiveSettings live;
    live.shadow = true;
    live.shadow_strength = 1.0f; // the occlusion follows it: more to measure
    auto backend = make_vulkan_backend(context, nullptr, 1, memory, TextureFilter::Auto, nullptr, &live);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    // The most the occlusion takes off the ground at the box's foot, in hundredths of what is there without it.
    const auto taken = [&](bool dust) {
        scene.set_dust(dust);
        std::vector<int> greys[2];
        for (const bool on : {false, true}) {
            live.ambient_occlusion = on;
            for (int i = 0; i < 3; ++i) {
                scene.picture();
                backend->flush();
                backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            }
            scene.dump(std::string(dust ? "dust" : "clear") + (on ? "_occlusion" : ""));
            for (float x = -100.0f; x <= 100.0f; x += 10.0f) {
                for (float z = 160.0f; z <= 200.0f; z += 10.0f) {
                    const float ground[3] = {x, 0.0f, z};
                    float sx = 0, sy = 0;
                    screen_of(ground, sx, sy);
                    greys[on ? 1 : 0].push_back(grey(scene.vram(static_cast<std::uint32_t>(sx), static_cast<std::uint32_t>(sy))));
                }
            }
        }
        int most = 0;
        for (std::size_t i = 0; i < greys[0].size(); ++i) most = std::max(most, 100 * (greys[0][i] - greys[1][i]) / std::max(greys[0][i], 1));
        return most;
    };
    const int clear = taken(false), dust = taken(true);
    std::printf("the occlusion at the box's foot: %d hundredths, under dust that covers half %d\n", clear, dust);
    MHF_CHECK(clear >= 10);
    MHF_CHECK(dust > 0 && dust * 100 <= clear * 65);
}

// A monster that moves fast, with four pictures in the window: one shadow in every picture. Without a map of its own it was in the big
// one, and the pictures between showed the flip before's shadow and this one's, each half as dark.
void check_monster(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    live.ambient_occlusion = false;
    live.views = 4;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, nullptr, &live, 120);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    scene.set_figure_size(150.0f, 700.0f);
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    int pictures = 0, least = 1 << 30, most = 0, half = 0;
    for (int i = 0; i < 24; ++i) {
        scene.set_figures(true, i % 2 == 0 ? -250.0f : 250.0f);
        scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        while (backend->next_wakeup()) {
            backend->tick();
            if (i < 14 || !view->read(picture, w, h) || w != 480u || h != 272u) continue;
            int whole = 0, light = 0; // pixels of the ground with all of the shade, and with some of it
            for (const std::uint32_t c : picture) {
                if ((c & 0xFFu) != (c >> 8u & 0xFFu) || (c & 0xFFu) != (c >> 16u & 0xFFu) || grey(c) < 40) continue; // not the ground
                if (grey(c) <= 108) ++whole;
                else if (grey(c) < grey(kGround) - 6) ++light;
            }
            ++pictures;
            least = std::min(least, whole), most = std::max(most, whole), half = std::max(half, light);
            if (std::getenv("MHF_TEST_TELL") != nullptr) std::printf("  flip %d: whole %d, light %d\n", i, whole, light);
        }
    }
    std::printf("a monster moving, four views: %d pictures, the whole shade on %d to %d pixels, a part of it on at most %d\n", pictures, least, most, half);
    MHF_CHECK(pictures > 0 && most > 200);
    MHF_CHECK(least * 100 >= most * 80);
}

// Two monsters over 1200 units at once, both moving: each has its shadow in every picture. Counted apart, by the half of the picture.
void check_two_monsters(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory, int views) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    live.ambient_occlusion = false;
    live.views = views;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, nullptr, &live, 120);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    scene.set_figure_size(60.0f, 1300.0f);
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    int pictures = 0, least[2] = {1 << 30, 1 << 30}, most[2] = {};
    for (int i = 0; i < 24; ++i) {
        const float x = i % 2 == 0 ? -100.0f : 100.0f;
        scene.set_figures(true, -500.0f + x);
        scene.set_second_figure(1100.0f, 900.0f + x); // across its shadow: the one before and this one lie apart
        scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
        backend->flush();
        if (i == 20) scene.dump("two_monsters");
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        while (backend->next_wakeup()) {
            backend->tick();
            if (i < 14 || !view->read(picture, w, h) || w != 480u || h != 272u) continue;
            int whole[2] = {};
            for (std::size_t at = 0; at < picture.size(); ++at) {
                const std::uint32_t c = picture[at];
                if ((c & 0xFFu) != (c >> 8u & 0xFFu) || (c & 0xFFu) != (c >> 16u & 0xFFu) || grey(c) < 40) continue; // not the ground
                if (grey(c) <= 108) ++whole[at % 480u < 240u ? 0 : 1];
            }
            ++pictures;
            for (int k = 0; k < 2; ++k) least[k] = std::min(least[k], whole[k]), most[k] = std::max(most[k], whole[k]);
            if (std::getenv("MHF_TEST_TELL") != nullptr) std::printf("  flip %d: whole %d left, %d right\n", i, whole[0], whole[1]);
        }
    }
    std::printf("two monsters moving, %d views: %d pictures, the whole shade on %d to %d pixels left, %d to %d right\n", views, pictures, least[0], most[0], least[1], most[1]);
    MHF_CHECK(pictures > 0);
    for (int k = 0; k < 2; ++k) MHF_CHECK(most[k] > 200 && least[k] * 100 >= most[k] * 80);
}

// The internal resolution changed while in-between pictures with everything on (shadows, occlusion, smoothing) are shown and
// the menu is open over them, step by step down to the PSP's own and in leaps: the pictures stay right at each. (The game went
// away on the PS5 seconds after 8x to 1x, 2026-12-24.) Under the validation layer nothing may be told either.
void check_scale(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    live.smaa = true;
    OverlayImage overlay;
    auto backend = make_vulkan_backend(context, view.get(), 4, memory, TextureFilter::Auto, &overlay, &live, 120);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    const Probes at = probes();
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    const auto flips = [&](int n) {
        for (int i = 0; i < n; ++i) {
            scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
            backend->flush();
            backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            // The three in-between pictures; with the menu open there is always one more to come, the menu drawn again.
            for (int ticks = 0; ticks < 6 && backend->next_wakeup(); ++ticks) backend->tick();
        }
    };
    const auto menu = [&](bool open) {
        std::lock_guard lock(overlay.mutex);
        overlay.continuous = open;
    };
    flips(4);
    for (const int scale : {3, 2, 1, 4, 1, 2, 1}) {
        menu(true);
        live.scale = scale;
        flips(1); // the next change may come at once: held down, a choice runs through its values
        if (scale == 3) continue;
        flips(6);
        menu(false);
        flips(6);
        MHF_CHECK(view->read(picture, w, h) && w == 480u && h == 272u);
        if (picture.size() != 480u * 272u) return;
        const auto pixel = [&](const std::uint32_t *p) { return grey(picture[p[1] * w + p[0]]); };
        std::printf("scale %d: shade %d, sun %d\n", scale, pixel(at.shade), pixel(at.sun));
        MHF_CHECK(pixel(at.shade) < grey(kGround) - 30);
        MHF_CHECK(pixel(at.sun) >= grey(kGround) - 3);
    }
}

// Two players: the shade at the picture's full size, and at half of it once the GPU is said to have no time left (ShadowLoad).
void check_load(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    live.views = 2;
    auto backend = make_vulkan_backend(context, view.get(), 2, memory, TextureFilter::Auto, nullptr, &live, 60);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    const Probes at = probes();
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    const auto look = [&](const char *name) {
        MHF_CHECK(view->read(picture, w, h) && w == 480u && h == 272u);
        if (picture.size() != 480u * 272u) return;
        const auto pixel = [&](const std::uint32_t *p) { return grey(picture[p[1] * w + p[0]]); };
        std::printf("%s: shade %d, sun %d\n", name, pixel(at.shade), pixel(at.sun));
        MHF_CHECK(pixel(at.shade) < grey(kGround) - 30);
        MHF_CHECK(pixel(at.sun) >= grey(kGround) - 3);
    };
    // Always an even number of flips, so the marker is in the same place in every picture looked at.
    const auto flips = [&](int n) {
        for (int i = 0; i < n; ++i) {
            scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
            backend->flush();
            backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            for (int ticks = 0; ticks < 3 && backend->next_wakeup(); ++ticks) backend->tick();
        }
    };
    const auto differing = [](const std::vector<std::uint32_t> &a, const std::vector<std::uint32_t> &b) {
        int n = 0;
        for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) n += ((a[i] ^ b[i]) & 0xFFFFFFu) != 0 ? 1 : 0;
        return n;
    };
    flips(6);
    look("two players, full size");
    const std::vector<std::uint32_t> full = picture;
    flips(4);
    look("two players, full size still");
    const int still = differing(full, picture);
    // Another view that keeps the GPU busy all of the time.
    const int other = 0;
    context.shadow_load.view(&other, 120.0, 1920.0 * 1088.0, true, false);
    for (int i = 0; i < 400; ++i) context.shadow_load.frame(1e12 + 2.0 * i, 1e12 + 2.0 * i + 2.0, true);
    MHF_CHECK(context.shadow_load.half());
    flips(4);
    look("two players, half size");
    // The shadows' edges are coarser: without a difference the half size was never drawn.
    const int coarser = differing(full, picture);
    std::printf("pixels that differ: %d at full size, %d at half\n", still, coarser);
    MHF_CHECK(coarser > 2 * still + 20);
    context.shadow_load.leave(&other);
    live.views = 1;
    flips(4);
    look("one player again");
    MHF_CHECK(!context.shadow_load.half());
}

// No memory: images over a size are refused, as on a console whose memory is full.
VkDeviceSize most_memory = ~VkDeviceSize{0};
VkDeviceSize largest_memory = 0; // asked for and given
int refused = 0; // so many are refused whatever their size
PFN_vkAllocateMemory real_allocate = nullptr;
VKAPI_ATTR VkResult VKAPI_CALL allocate_up_to(VkDevice device, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *callbacks,
                                              VkDeviceMemory *memory) {
    if (info->allocationSize > most_memory || refused > 0) {
        if (refused > 0) --refused;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    largest_memory = std::max(largest_memory, info->allocationSize);
    return real_allocate(device, info, callbacks, memory);
}

// The shadows' quality changed while the game runs: no picture without them, the in-between ones neither.
void check_quality(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    live.shadow_quality = 0;
    OverlayImage overlay;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, &overlay, &live, 120);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    const Probes at = probes();
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    int shown = 0, lit = 0;
    const auto look = [&] {
        MHF_CHECK(view->read(picture, w, h));
        ++shown;
        if (picture.size() == 480u * 272u && grey(picture[at.shade[1] * w + at.shade[0]]) >= grey(kGround) - 30) ++lit;
    };
    const auto flips = [&](int n) {
        for (int i = 0; i < n; ++i) {
            scene.picture();
            backend->flush();
            if (backend->next_wakeup()) { // the game is faster than the display, as on the console: the last ones come during the next flip
                backend->tick();
                look();
            }
            backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            for (int k = 0; k < 2 && backend->next_wakeup(); ++k) {
                backend->tick();
                look();
            }
        }
    };
    flips(8);
    shown = lit = 0;
    for (const int quality : {2, 1, 0, 1}) {
        live.shadow_quality = quality;
        flips(6);
        std::printf("quality %d: %d of %d pictures without the shadow\n", quality, lit, shown);
    }
    MHF_CHECK(shown > 40);
    MHF_CHECK(lit == 0);
    // Memory for the small maps only: the smaller ones it is. Asked again with room: the big ones.
    real_allocate = std::exchange(context.api.vkAllocateMemory, &allocate_up_to);
    most_memory = 24u << 20u; // (a map of 2048 takes 16)
    live.shadow_quality = 2;
    flips(6);
    MHF_CHECK(lit == 0);
    // Not even for those: none, until the player chooses again.
    most_memory = 8u << 20u;
    live.shadow_quality = 1;
    flips(6);
    most_memory = ~VkDeviceSize{0};
    live.shadow_quality = 0;
    flips(6);
    lit = 0;
    largest_memory = 0;
    live.shadow_quality = 2;
    flips(6);
    MHF_CHECK(largest_memory >= 8192u * 8192u);
    MHF_CHECK(lit == 0);
    backend.reset();
    context.api.vkAllocateMemory = real_allocate;
}

// An internal resolution there is no memory for is not taken, and the pictures go on (they stood still for good). Nor is
// harm done when only an in-between picture's target finds none: the flip's own picture shows.
void check_no_memory(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.smaa = true;
    OverlayImage overlay;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, &overlay, &live, 120);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    std::uint32_t w = 0, h = 0;
    constexpr VkDeviceSize kAll = ~VkDeviceSize{0};
    VkDeviceSize in_between = kAll; // the most memory while the in-between pictures are drawn
    const auto flip = [&](float marker) {
        scene.picture(marker);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        const VkDeviceSize before = std::exchange(most_memory, std::min(most_memory, in_between));
        while (backend->next_wakeup()) backend->tick();
        most_memory = before;
        std::vector<std::uint32_t> picture;
        MHF_CHECK(view->read(picture, w, h));
        return picture;
    };
    const auto moves = [&] { // the marker is seen to move: the pictures shown are new ones
        for (int i = 0; i < 6; ++i) flip(i % 2 == 0 ? 440.0f : 470.0f);
        return flip(440.0f) != flip(470.0f);
    };
    const auto pictures = [&] { // shown after a flip, once things have settled: the flip's own and the in-between ones
        for (int i = 0; i < 12; ++i) flip(i % 2 == 0 ? 440.0f : 470.0f);
        scene.picture(440.0f);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        int n = 0;
        for (; backend->next_wakeup(); ++n) backend->tick();
        return n;
    };
    real_allocate = std::exchange(context.api.vkAllocateMemory, &allocate_up_to);
    MHF_CHECK(moves());
    most_memory = 4u << 20u; // a target at 4x takes 8.5 MB
    live.scale = 4;
    MHF_CHECK(moves());
    MHF_CHECK(live.scale_taken.exchange(0) == 1); // refused, and the menu hears of it
    most_memory = kAll;
    live.scale = 2;
    MHF_CHECK(moves());
    in_between = 4u << 20u;
    live.scale = 4;
    MHF_CHECK(moves());
    MHF_CHECK(pictures() == 4); // it went back by itself: the in-between pictures are there again
    in_between = kAll;
    MHF_CHECK(moves());
    // The memory goes after the change was made, before the targets are: a lower resolution, not an end to the pictures.
    live.scale = 4;
    flip(440.0f);
    most_memory = 4u << 20u;
    for (int i = 0; i < 20; ++i) flip(440.0f);
    MHF_CHECK(moves());
    MHF_CHECK(live.scale_taken.exchange(0) == 2); // one step, not down to 1
    most_memory = kAll;
    // None at all for a few flips, even at 1x: the pictures come back with the memory.
    live.scale = 1;
    MHF_CHECK(moves());
    live.scale = 2;
    flip(440.0f);
    refused = 5; // the change makes the targets again
    live.scale = 1;
    flip(440.0f);
    for (int i = 0; i < 20; ++i) flip(440.0f);
    MHF_CHECK(refused == 0);
    MHF_CHECK(moves());
    backend.reset();
    context.api.vkAllocateMemory = real_allocate;
}

// The frame rate changed while the in-between pictures of the flip before are still to come (the Video tab's row): they drew
// from batches the change had let go of, and the game went away (PS5, 2026-12-24).
void check_rate(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.shadow = true;
    live.smaa = true;
    OverlayImage overlay;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, &overlay, &live, 120);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    const Probes at = probes();
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    const auto flips = [&](int n) {
        for (int i = 0; i < n; ++i) {
            scene.picture(i % 2 == 0 ? 460.0f : 470.0f);
            backend->flush();
            backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            while (backend->next_wakeup()) backend->tick();
        }
    };
    flips(4);
    for (const int fps : {180, 150, 120, 90, 60, 30, 180, 30, 120}) {
        live.fps = fps;
        flips(5);
        MHF_CHECK(view->read(picture, w, h) && w == 480u && h == 272u);
        if (picture.size() != 480u * 272u) return;
        const auto pixel = [&](const std::uint32_t *p) { return grey(picture[p[1] * w + p[0]]); };
        std::printf("rate %d: shade %d, sun %d\n", fps, pixel(at.shade), pixel(at.sun));
        MHF_CHECK(pixel(at.shade) < grey(kGround) - 30);
        MHF_CHECK(pixel(at.sun) >= grey(kGround) - 3);
    }
}

} // namespace

int main() {
    // The targets go back into VRAM after every list (read once, when the renderer first needs it).
#if defined(_WIN32)
    _putenv_s("MHF_VK_READBACK", "1");
    _putenv_s("MHF_VK_DUMP_EVEN", "1"); // every in-between picture, however busy the machine
    _putenv_s("MHF_SHADOW_PAUSE_MS", "60000"); // a slow picture is no load
#else
    setenv("MHF_VK_READBACK", "1", 1);
    setenv("MHF_VK_DUMP_EVEN", "1", 1); // every in-between picture, however busy the machine
    setenv("MHF_SHADOW_PAUSE_MS", "60000", 1); // a slow picture is no load
#endif
    mhf::host::SdlHost host;
    mhf::host::HostOptions options;
    options.title = "test_shadows_vk";
    options.hidden = true;
    options.vulkan = true;
    mhf::host::VulkanWindow window;
    if (!host.open(options) || !host.vulkan_window(window)) {
        std::printf("no Vulkan loader: skipped\n");
        return kSkipCode;
    }
    mhf::psp::vk::WindowHooks hooks; // no surface: the renderer draws off screen
    hooks.get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(window.get_instance_proc_addr);
    auto context = mhf::psp::vk::Context::create(hooks);
    if (!context) {
        std::printf("no Vulkan 1.1 device: skipped\n");
        return kSkipCode;
    }
    exercise([&](psprecomp::GuestMemory &memory, mhf::psp::LiveSettings &live) {
        return mhf::psp::make_vulkan_backend(*context, nullptr, 1, memory, mhf::psp::TextureFilter::Auto, nullptr, &live);
    });
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    check_between(*context, memory);
    check_passing(*context, memory);
    check_ground_line(*context, memory);
    check_dust(*context, memory);
    check_zoom(*context, memory);
    check_figures(*context, memory);
    check_monster(*context, memory);
    for (const int views : {1, 4}) check_two_monsters(*context, memory, views);
    check_scale(*context, memory);
    check_load(*context, memory);
    check_rate(*context, memory);
    check_no_memory(*context, memory);
    check_quality(*context, memory);
    return mhf::test::finish(kSuite);
}

#endif
