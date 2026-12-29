// The game's own round shadows, hidden while the projected ones are drawn (Planner::hidden_round_shadow), and what is
// drawn from the same image and must stay: dust, and smoke that burns out. Colours as the game was seen to use them. No GPU.
#include "check.hpp"
#include "ge.hpp"
#include "gl_backend.hpp"
#include "shadow_planner.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

namespace {
constexpr std::uint32_t kList = 0x08100000u, kTexture = 0x08200000u;

// A triangle over one place of the image, 0.1 wide, from u, v.
std::array<mhf::psp::gpu::Vertex, 3> piece(float u, float v, float r, float g, float b, float a) {
    std::array<mhf::psp::gpu::Vertex, 3> t{};
    for (std::size_t i = 0; i < 3; ++i) {
        t[i].u = u + (i == 1 ? 0.1f : 0.0f);
        t[i].v = v + (i == 2 ? 0.1f : 0.0f);
        t[i].r = r;
        t[i].g = g;
        t[i].b = b;
        t[i].a = a;
        t[i].has_world = true;
    }
    return t;
}
} // namespace

// The jungle cave's shaft of light, one of the map's own textures: what is culled of it takes its batch across 64 triangles from
// picture to picture, and it jumped in brightness each time it was taken for an effect. A fading effect of the game's stays one.
struct Tinted {
    std::uint8_t color[4];
};
void check_shaft(mhf::psp::shadow::Planner &planner) {
    mhf::psp::shadow::Batch b;
    b.textured = b.blended = b.depth_test = b.depth_write = true;
    b.layer = 3;
    b.largest_draw = 2;
    const auto effect = [&](std::size_t triangles, std::uint8_t alpha) {
        const std::vector<Tinted> v(triangles * 3u, Tinted{{255, 255, 255, alpha}});
        return planner.effect(b, std::span<const Tinted>(v));
    };
    b.moving = false;
    b.tex_hash = 1;
    effect(20, 136);
    MHF_CHECK(!effect(66, 204));
    MHF_CHECK(!effect(63, 204));
    b.moving = true;
    b.tex_hash = 2;
    MHF_CHECK(!effect(20, 204));
    MHF_CHECK(effect(20, 136));
    MHF_CHECK(effect(20, 204));
}

int main() {
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    const auto put = [&memory](std::uint32_t at, std::uint32_t word) { std::memcpy(memory.raw_pointer(at, 4u), &word, 4u); };
    for (std::uint32_t i = 0; i < 32u * 32u; ++i) put(kTexture + 4u * i, 0xFFC8C8C8u); // grey
    mhf::psp::gpu::Ge ge(memory);
    const std::uint32_t words[] = {
        (0x1Eu << 24u) | 1u, (0x21u << 24u) | 1u, (0xE7u << 24u) | 1u, // textured, blended, no depth written
        (0xDBu << 24u) | 0x00FF0006u, (0xDFu << 24u) | 0x32u,          // the round shadows' alpha test and blending
        (0xA0u << 24u) | (kTexture & 0xFFFFF0u), (0xA8u << 24u) | ((kTexture >> 24u) << 16u) | 32u,
        (0xB8u << 24u) | (5u << 8u) | 5u, (0xC2u << 24u), (0xC3u << 24u) | 3u, // 32 x 32, 8888
        (0x0Fu << 24u), (0x0Cu << 24u)};
    for (std::uint32_t i = 0; i < std::size(words); ++i) put(kList + 4u * i, words[i]);
    ge.run(kList, 0, {});

    const auto live = std::make_unique<mhf::psp::LiveSettings>();
    live->shadow = true;
    mhf::psp::shadow::Planner planner(*live);
    check_shaft(planner);
    const auto hidden = [&](float u, float v, float r, float g, float b, float a) {
        const auto t = piece(u, v, r, g, b, a);
        return planner.hidden_round_shadow(ge, t[0], t[1], t[2]);
    };
    MHF_CHECK(!hidden(0.6f, 0.1f, 50, 50, 50, 200)); // nothing is known of this image yet
    MHF_CHECK(!hidden(0.6f, 0.1f, 28, 20, 16, 195)); // smoke, nearly burnt out
    MHF_CHECK(hidden(0.6f, 0.1f, 25, 25, 25, 16));   // a hunter's all the same, fading in as a zone begins
    MHF_CHECK(hidden(0.6f, 0.1f, 25, 25, 25, 255));  // a hunter's
    MHF_CHECK(hidden(0.6f, 0.1f, 25, 25, 25, 96));   // fading
    MHF_CHECK(hidden(0.2f, 0.1f, 50, 50, 50, 209));  // a monster's: another place of that size, as dark
    MHF_CHECK(!hidden(0.6f, 0.1f, 90, 94, 92, 229)); // dust
    // Smoke from a foot in lava, from orange to black: never hidden on its way.
    const float smoke[][4] = {{128, 48, 0, 255}, {61, 20, 0, 215}, {50, 15, 0, 209}, {28, 5, 0, 195}, {15, 0, 0, 176}, {9, 0, 0, 101}, {4, 0, 0, 38}};
    for (const auto &c : smoke) {
        MHF_CHECK(!hidden(0.6f, 0.1f, c[0], c[1], c[2], c[3]));
        MHF_CHECK(!hidden(0.2f, 0.1f, c[0], c[1], c[2], c[3]));
    }
    live->shadow = false;
    MHF_CHECK(!hidden(0.6f, 0.1f, 25, 25, 25, 255)); // the game's own when ours are off
    return mhf::test::finish("the game's round shadows");
}
