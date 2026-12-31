// Texture packs and HD text as both GPU renderers draw them (frontend/texture_replacer.hpp, frontend/hd_text.hpp): built
// as test_texture_pack_gl (OpenGL) and test_texture_pack_vk (Vulkan, issue #216), the same checks. A made-up pack in a folder of its own replaces a made-up
// texture: the game's texture is drawn until the pack's image is decoded, then the image, also with the mip levels made
// here; the menu's switch turns the pack off and on again. A second pack, as MHForever's built-in textures, replaces
// another. A page of text with two glyphs the runtime noted is drawn at eight times its size (the glyphs from their
// coverage, not from the game's texels), and drawn again where the game's page changed. The targets are read back into
// VRAM (MHF_GL_READBACK, MHF_VK_READBACK). With Vulkan also the enhanced fires where a pack replaces the flames. No game data: every texture and image is made here. Runs off screen in CI
// (SDL's offscreen video driver, Mesa's llvmpipe and lavapipe); exits with code 77 (CTest SKIP_RETURN_CODE) only when
// there is no OpenGL 3.3 or no Vulkan.

#include "check.hpp"
#include "ge.hpp"
#include "mhf/psp/font_glyphs.hpp"
#include "texture_images.hpp"
#include "texture_making.hpp"
#include "texture_pack.hpp"
#include "texture_replacer.hpp"
#if defined(MHF_TEST_OPENGL)
#include "gl_backend.hpp"

#include <SDL3/SDL.h>
#else
#include "fire.hpp"
#include "host/sdl_host.hpp"
#include "vk_backend.hpp"
#include "vk_compositor.hpp"
#include "vk_view.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace textures = mhf::psp::textures;

constexpr int kSkipCode = 77;
#if defined(MHF_TEST_OPENGL)
constexpr const char *kSuite = "texture packs OpenGL";
#else
constexpr const char *kSuite = "texture packs Vulkan";
#endif
constexpr std::uint32_t kList = 0x08100000u;    // a display list that only sets the state, in user memory
constexpr std::uint32_t kTexture = 0x08200000u; // a 16x16 8888 texture
constexpr std::uint32_t kOther = 0x08201000u;   // another, for the built-in pack
constexpr std::uint32_t kPage = 0x08202000u;    // a 32x16 4-bit page of text
constexpr std::uint32_t kClut = 0x08203000u;    // its palette
constexpr std::uint32_t kTall = 0x08210000u;    // a 16x512 8888 texture, drawn down to row 256
constexpr std::uint32_t kRed = 0xFF0000FFu, kGreen = 0xFF00FF00u, kBlue = 0xFFFF0000u, kYellow = 0xFF00FFFFu;
constexpr std::uint32_t kBlack = 0xFF000000u, kGrey = 0xFF404040u, kWhite = 0xFFFFFFFFu;

using mhf::psp::gpu::DrawInfo;
using mhf::psp::gpu::Vertex;

Vertex vertex(float x, float y, float u, float v) {
    Vertex out;
    out.x = x;
    out.y = y;
    out.z = 0.0f;
    out.w = 1.0f;
    out.u = u;
    out.v = v;
    out.r = out.g = out.b = out.a = 255.0f;
    return out;
}

struct Texture {
    std::uint32_t address{}, format{}, log2_width{}, log2_height{}, stride{};
};

class Scene {
public:
    Scene(psprecomp::GuestMemory &memory, mhf::psp::gpu::Backend &backend) : memory_(memory), ge_(memory), backend_(backend) {}

    // 2D into the framebuffer at the start of VRAM (8888, rows of 512) with `texture` replacing the colour, nearest,
    // clamped; a 4-bit texture with the palette at kClut.
    void state(const Texture &texture) {
        const std::uint32_t words[] = {
            0x9Cu << 24u,                                                      // framebuffer at VRAM 0
            (0x9Du << 24u) | 512u,                                             // a row of 512
            (0xD2u << 24u) | 3u,                                               // 8888
            (0xD4u << 24u),                                                    // scissor from 0,0
            (0xD5u << 24u) | 479u | (271u << 10u),                             // to 479,271
            (0x12u << 24u) | (1u << 23u),                                      // through mode
            (0x1Eu << 24u) | 1u,                                               // textured
            (0xA0u << 24u) | (texture.address & 0xFFFFF0u),                    // its address
            (0xA8u << 24u) | ((texture.address >> 8u) & 0x0F0000u) | texture.stride,
            (0xB8u << 24u) | texture.log2_width | (texture.log2_height << 8u), // its size
            (0xC3u << 24u) | texture.format,
            (0xC6u << 24u),                                                    // nearest
            (0xC7u << 24u) | 0x101u,                                           // clamped
            (0xC9u << 24u) | 3u | 0x100u,                                      // replace, with its alpha
            (0xB0u << 24u) | (kClut & 0xFFFFF0u),                              // the palette
            (0xB1u << 24u) | ((kClut >> 8u) & 0x0F0000u),
            (0xC5u << 24u) | 3u | (0xFFu << 8u),                               // 8888 entries
            (0xC4u << 24u) | 2u,                                               // 16 of them
            0x0Cu << 24u,                                                      // END
        };
        std::memcpy(memory_.raw_pointer(kList, sizeof words), words, sizeof words);
        ge_.run(kList, 0, {});
    }
    void sprite(float x1, float y1, float x2, float y2, float u2, float v2) {
        DrawInfo info;
        info.through = true;
        backend_.draw_started(info);
        backend_.sprite(ge_, vertex(x1, y1, 0.0f, 0.0f), vertex(x2, y2, u2, v2));
    }
    // Black everywhere, and the depth 0: the farthest, as the game has it.
    void clear() {
        const std::uint32_t words[] = {
            0x9Cu << 24u, (0x9Du << 24u) | 512u, (0xD2u << 24u) | 3u, 0xD4u << 24u, (0xD5u << 24u) | 479u | (271u << 10u),
            (0x12u << 24u) | (1u << 23u), (0xD3u << 24u) | 1u | 0x700u, 0x0Cu << 24u,
        };
        run(words, sizeof words);
        DrawInfo info;
        info.through = info.clear = true;
        backend_.draw_started(info);
        Vertex a = vertex(0, 0, 0, 0), b = vertex(480, 272, 0, 0);
        for (Vertex *v : {&a, &b}) v->r = v->g = v->b = v->a = 0.0f;
        backend_.sprite(ge_, a, b);
        backend_.flush();
        const std::uint32_t after[] = {0xD3u << 24u, 0x0Cu << 24u};
        run(after, sizeof after);
    }
    // The first of 4 x 4 pictures of `texture` on an upright sheet in 3D, 500 from the eye, from 100,100 to 200,200 on the
    // screen, added as light.
    // `layer`: the game's; `mode`: how it is blended.
    void fire_sheet(const Texture &texture, std::uint32_t layer = DrawInfo::kNoLayer, std::uint32_t mode = 0x0A2u, float x = 100.0f) {
        state(texture);
        const std::uint32_t words[] = {
            0x12u << 24u,                // not through mode
            (0x21u << 24u) | 1u,         // blended:
            (0xDFu << 24u) | mode,       // source alpha, and all of what is there
            (0xE1u << 24u) | 0xFFFFFFu,
            (0xC9u << 24u) | 0x100u,     // times the colour, with its alpha
            0x0Cu << 24u,
        };
        run(words, sizeof words);
        DrawInfo info;
        info.layer = layer;
        info.world = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, -500};
        info.view = {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        info.projection[0] = 1.5f, info.projection[5] = 2.6f, info.projection[10] = -1.02f, info.projection[11] = -1.0f, info.projection[14] = -40.0f;
        info.viewport = {240.0f, -136.0f, -32000.0f, 2048.0f, 2048.0f, 32000.0f, 2048.0f - 240.0f, 2048.0f - 136.0f};
        backend_.draw_started(info);
        const auto corner = [this](float x, float y, float u, float v) {
            Vertex c = vertex(x, y, u, v);
            c.z = z;
            c.w = 1.0f / 500.0f;
            return c;
        };
        const Vertex a = corner(x, 100, 0, 0), b = corner(x + 100, 100, 0.25f, 0), c = corner(x, 200, 0, 0.25f), d = corner(x + 100, 200, 0.25f, 0.25f);
        backend_.triangle(ge_, a, b, c);
        backend_.triangle(ge_, b, d, c);
        const std::uint32_t after[] = {0x21u << 24u, 0x0Cu << 24u}; // not blended
        backend_.flush();
        run(after, sizeof after);
    }
    // The 3D from here on is tested against the depth (nearer or as near passes), and written into it if `write`; or neither.
    void depth(bool test, bool write) {
        const std::uint32_t words[] = {(0x23u << 24u) | (test ? 1u : 0u), (0xDEu << 24u) | 7u, (0xE7u << 24u) | (write ? 0u : 1u), 0x0Cu << 24u};
        run(words, sizeof words);
    }
    float z = 1920.0f; // the next sheet's depth
    [[nodiscard]] std::uint32_t vram(std::uint32_t x, std::uint32_t y) const {
        std::uint32_t c = 0;
        std::memcpy(&c, memory_.raw_pointer(psprecomp::GuestMemory::kVramPhysicalBase + (y * 512u + x) * 4u, 4), 4);
        return c;
    }

private:
    void run(const std::uint32_t *words, std::size_t bytes) {
        std::memcpy(memory_.raw_pointer(kList, static_cast<std::uint32_t>(bytes)), words, bytes);
        ge_.run(kList, 0, {});
    }

    psprecomp::GuestMemory &memory_;
    mhf::psp::gpu::Ge ge_;
    mhf::psp::gpu::Backend &backend_;
};

void fill(psprecomp::GuestMemory &memory, std::uint32_t address, std::uint32_t words, std::uint32_t value) {
    auto *p = memory.raw_pointer(address, words * 4u);
    for (std::uint32_t i = 0; i < words; ++i) std::memcpy(p + i * 4u, &value, 4);
}

// A pack in `folder` whose textures.ini names `image` (a size x size PNG of `colour`) for the 16x16 8888 texture at
// `address`, keyed as the renderer keys it (the quick hash). `tall`: also one for the 16x512 texture, down to row 256.
void make_pack(psprecomp::GuestMemory &memory, const fs::path &folder, std::uint32_t address, std::uint32_t size,
               std::uint32_t colour, bool tall = false) {
    fs::create_directories(folder);
    textures::TextureFacts facts;
    facts.address = address;
    facts.buffer_width = 16;
    facts.format = 3;
    facts.width = facts.height = 16;
    facts.dimension = 4u | (4u << 8u);
    textures::Key key;
    std::uint32_t covered_w = 0, covered_h = 0;
    const auto reader = [&memory](std::uint32_t at, std::uint32_t bytes) -> const std::uint8_t * { return memory.raw_pointer(at, bytes); };
    MHF_CHECK(textures::Pack::keys_only()->key_of(facts, reader, key, covered_w, covered_h));
    std::ofstream(folder / "textures.ini", std::ios::binary) << "[options]\nversion = 1\nhash = quick\n\n[hashes]\n"
                                                             << textures::format_key(key) << " = replacement.png\n";
    const std::vector<std::uint32_t> pixels(std::size_t(size) * size, colour);
    MHF_CHECK(textures::write_png(folder / "replacement.png", size, size, pixels.data()));
    if (!tall) return;
    // Only its upper half is replaced, a texture in itself to the key.
    facts.address = kTall;
    facts.height = 256;
    facts.dimension = 4u | (9u << 8u); // the texture's own size
    MHF_CHECK(textures::Pack::keys_only()->key_of(facts, reader, key, covered_w, covered_h));
    char range[64];
    std::snprintf(range, sizeof range, "0x%08X,16,512 = 16,256\n", static_cast<unsigned>(kTall));
    std::ofstream(folder / "textures.ini", std::ios::binary | std::ios::app) << textures::format_key(key) << " = tall.png\n\n[hashranges]\n" << range;
    // Large, so that it is not there at once.
    const std::vector<std::uint32_t> large(2048u * 2048u, colour);
    MHF_CHECK(textures::write_png(folder / "tall.png", 2048, 2048, large.data()));
}

using MakeBackend = std::function<std::unique_ptr<mhf::psp::gpu::Backend>(psprecomp::GuestMemory &, mhf::psp::LiveSettings &)>;

int exercise(const MakeBackend &make_backend, const fs::path &scratch) {
    using namespace mhf::psp;
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    fill(memory, kTexture, 16u * 16u, kRed);
    fill(memory, kOther, 16u * 16u, kBlue);
    fill(memory, kTall, 16u * 256u, kRed);
    fill(memory, kTall + 16u * 256u * 4u, 16u * 256u, kBlue); // what no draw shows
    make_pack(memory, scratch / "pack", kTexture, 64, kGreen, true);
    make_pack(memory, scratch / "builtin", kOther, 32, kYellow);
    make_pack(memory, scratch / "second", kTexture, 64, kBlue); // its files are called as the first one's
    // The page: every texel 1 (grey), the palette black, grey, ..., white; two glyphs side by side, each covering its
    // half at eight times the size (as the runtime notes them when the game draws text).
    fill(memory, kPage, 32u * 16u / 8u, 0x11111111u);
    std::uint32_t palette[16];
    for (std::uint32_t i = 0; i < 16; ++i) palette[i] = i == 0 ? kBlack : i == 1 ? kGrey : i == 15 ? kWhite : 0xFF808080u;
    std::memcpy(memory.raw_pointer(kClut, sizeof palette), palette, sizeof palette);
    for (int half = 0; half < 2; ++half) {
        font_glyphs::Glyph g;
        g.code = 0x41u + static_cast<std::uint32_t>(half);
        g.x = half * 16;
        g.width = 16;
        g.height = 16;
        g.clip_x1 = 32;
        g.clip_y1 = 16;
        g.hd_x = half * 128;
        auto coverage = std::make_shared<font_glyphs::Coverage>();
        coverage->width = coverage->height = 128;
        coverage->values.assign(128u * 128u, 255);
        g.hd = coverage;
        font_glyphs::placed(memory, kPage, 32, 16, g);
    }

    LiveSettings live;
    live.texture_pack_folder = textures::utf8(scratch / "pack");
    live.builtin_textures_folder = textures::utf8(scratch / "builtin");
    live.other_texture_packs = {"", textures::utf8(scratch / "second")}; // the one between is not there
    auto backend = make_backend(memory, live);
    MHF_CHECK(backend != nullptr);
    if (!backend) return mhf::test::finish(kSuite);
    Scene scene(memory, *backend);
    const Texture texture{kTexture, 3, 4, 4, 16}, other{kOther, 3, 4, 4, 16}, page{kPage, 4, 5, 4, 32};
    // One flip drawing the texture at 100,100 (64x64: the pack's image at its size) and at 200,100 (8x8: a quarter of
    // it, from its mip levels when there are), the other at 300,100, and the page at 100,200 (twice its size).
    const auto flip = [&] {
        scene.state(texture);
        scene.sprite(100, 100, 164, 164, 16, 16);
        scene.sprite(200, 100, 208, 108, 16, 16);
        scene.state(other);
        scene.sprite(300, 100, 332, 132, 16, 16);
        scene.state(page);
        scene.sprite(100, 200, 164, 232, 32, 16);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
    };
    // Flips until `done` (the images are decoded on threads of their own), at most for five seconds.
    const auto until = [&](const std::function<bool()> &done) {
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            flip();
            if (done() || std::chrono::steady_clock::now() > give_up) return done();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };

    // The first flip draws the game's textures while the images are decoded (or the images, when they came quickly).
    // The page is drawn as HD text at once.
    flip();
    MHF_CHECK(scene.vram(132, 132) == kRed || scene.vram(132, 132) == kGreen);
    MHF_CHECK(scene.vram(316, 116) == kBlue || scene.vram(316, 116) == kYellow);
    MHF_CHECK(scene.vram(116, 216) == kWhite && scene.vram(148, 216) == kWhite); // the glyphs' coverage, not the grey texels
    // Then the pack's image, at its size and smaller, and the built-in one.
    MHF_CHECK(until([&] { return scene.vram(132, 132) == kGreen && scene.vram(316, 116) == kYellow; }));
    MHF_CHECK(scene.vram(204, 104) == kGreen);
    MHF_CHECK(scene.vram(98, 132) != kGreen && scene.vram(166, 132) != kGreen); // nothing drawn outside the sprite

    // The page changes: the right glyph's half goes back to the background, so only the left one is still there; its
    // image is drawn again in that part only.
    fill(memory, kPage + 8u, 1, 0);
    for (std::uint32_t row = 0; row < 16; ++row) fill(memory, kPage + row * 16u + 8u, 2, 0);
    flip();
    MHF_CHECK(scene.vram(116, 216) == kWhite);
    MHF_CHECK(scene.vram(148, 216) == kBlack);

    // The menu turns the pack off: the game's texture again (the built-in one stays), then on: the pack's again.
    live.texture_pack = false;
    flip();
    MHF_CHECK(scene.vram(132, 132) == kRed);
    MHF_CHECK(until([&] { return scene.vram(316, 116) == kYellow; }));
    live.texture_pack = true;
    MHF_CHECK(until([&] { return scene.vram(132, 132) == kGreen; }));
    // The other pack, the game's own while both are off, and the first again.
    live.texture_pack_used = 1;
    flip();
    MHF_CHECK(scene.vram(132, 132) == kGreen);
    live.texture_pack_used = 2;
    MHF_CHECK(until([&] { return scene.vram(132, 132) == kBlue && scene.vram(316, 116) == kYellow; }));
    live.texture_pack = false;
    flip();
    MHF_CHECK(scene.vram(132, 132) == kRed);
    live.texture_pack_used = 0;
    live.texture_pack = true;
    MHF_CHECK(until([&] { return scene.vram(132, 132) == kGreen; }));
    // A first pack that is made while the game runs: the second is drawn until then.
    {
        textures::Making making;
        making.state = textures::Making::State::running;
        textures::making() = &making;
        textures::Replacer replacer(textures::utf8(scratch / "pack"), live.texture_pack_game, {}, {});
        replacer.open_when_made();
        MHF_CHECK(replacer.pack() == nullptr && replacer.loader() != nullptr);
        making.state = textures::Making::State::done;
        replacer.open_when_made();
        MHF_CHECK(replacer.pack() != nullptr && replacer.pack()->size() > 0);
        textures::making() = nullptr;
        // The same for one after it, which is chosen once it is there.
        making.state = textures::Making::State::running;
        textures::making(1) = &making;
        textures::Replacer two(textures::utf8(scratch / "pack"), live.texture_pack_game, {}, {textures::utf8(scratch / "second")});
        const textures::Pack *first = two.pack();
        MHF_CHECK(first != nullptr && !two.use(1) && two.pack() == first);
        making.state = textures::Making::State::done;
        two.open_when_made();
        MHF_CHECK(two.use(1) && !two.use(1) && two.pack() != nullptr && two.pack() != first);
        textures::making(1) = nullptr;
    }
    // With mip levels made here: the same colour at its size and a quarter of it.
    live.texture_pack_mipmaps = true;
    MHF_CHECK(until([&] { return scene.vram(132, 132) == kGreen && scene.vram(204, 104) == kGreen; }));
    live.texture_pack_anisotropy = 4;
    MHF_CHECK(until([&] { return scene.vram(204, 104) == kGreen; }));

    // An image for the upper half of a texture: until it is there, the game's own upper half is drawn, not all of the texture.
    bool below = false, own = false;
    MHF_CHECK(until([&] {
        scene.state({kTall, 3, 4, 9, 16});
        scene.sprite(400, 0, 416, 256, 16, 256);
        backend->flush();
        const std::uint32_t c = scene.vram(408, 200);
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        below = below || c == kBlue;
        own = own || c == kRed;
        return c == kGreen;
    }));
    MHF_CHECK(!below);
    std::printf("the game's own drawn first: %s\n", own ? "yes" : "no");
    backend.reset();
    font_glyphs::forget(memory);
    return mhf::test::finish(kSuite);
}

#if !defined(MHF_TEST_OPENGL)

// The enhanced fires with a pack that replaces the game's flames and candles (found by the texels alone, as packs do it): at
// Original the pack's are drawn, at Enhanced the flame worked out by the renderer, never the pack's, and the pack's candles blended.
void exercise_fire(const MakeBackend &make_backend, const fs::path &scratch) {
    using namespace mhf::psp;
    constexpr std::uint32_t kFire = 0x08204000u, kDark = 0x08205000u; // a 32x32 4-bit texture, a black 16x16 8888 one
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    fill(memory, kFire, 32u * 32u / 8u, 0x11111111u);
    fill(memory, kDark, 16u * 16u, kBlack);
    std::uint32_t palette[16];
    for (std::uint32_t &c : palette) c = kGrey;
    std::memcpy(memory.raw_pointer(kClut, sizeof palette), palette, sizeof palette);
    {
        fs::create_directories(scratch / "fire");
        textures::TextureFacts facts;
        facts.address = kFire;
        facts.buffer_width = 32;
        facts.format = 4;
        facts.width = facts.height = 32;
        facts.dimension = 5u | (5u << 8u);
        facts.clut_format_word = (0xC5u << 24u) | 3u | (0xFFu << 8u);
        facts.clut = reinterpret_cast<const std::uint8_t *>(palette);
        facts.clut_last_bytes = facts.clut_max_bytes = sizeof palette;
        textures::Key key;
        std::uint32_t covered_w = 0, covered_h = 0;
        const auto reader = [&memory](std::uint32_t at, std::uint32_t bytes) -> const std::uint8_t * { return memory.raw_pointer(at, bytes); };
        MHF_CHECK(textures::Pack::keys_only()->key_of(facts, reader, key, covered_w, covered_h));
        std::ofstream(scratch / "fire" / "textures.ini", std::ios::binary) << "[options]\nversion = 1\nhash = quick\n\n[hashes]\n0000000000000000"
                                                                           << textures::format_key(key).substr(16) << " = fire.png\n";
        const std::vector<std::uint32_t> pixels(64u * 64u, kGreen);
        MHF_CHECK(textures::write_png(scratch / "fire" / "fire.png", 64, 64, pixels.data()));
    }
    const std::vector<std::uint32_t> shown(32u * 32u, kGrey); // what the game's texture shows

    for (const fire::Kind kind : {fire::Kind::Flames, fire::Kind::Candles}) {
        fire::stand_in = {fire::picture_hash(shown), kind};
        LiveSettings live;
        live.texture_pack_folder = textures::utf8(scratch / "fire");
        auto backend = make_backend(memory, live);
        MHF_CHECK(backend != nullptr);
        if (!backend) return;
        Scene scene(memory, *backend);
        const Texture dark{kDark, 3, 4, 4, 16}, burning{kFire, 4, 5, 5, 32};
        // A flip: black and the depth the farthest, the fire's sheet in 3D (100 to 200 each way, 500 from the eye), and a little 2D over it.
        const auto flip = [&] {
            scene.clear();
            scene.fire_sheet(burning);
            scene.state(dark);
            scene.sprite(470, 2, 474, 6, 16, 16);
            backend->flush();
            backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        };
        const auto count = [&](const std::function<bool(int, int, int)> &is) {
            int n = 0;
            for (std::uint32_t y = 102; y < 198; ++y) {
                for (std::uint32_t x = 102; x < 198; ++x) {
                    const std::uint32_t c = scene.vram(x, y);
                    if (is(static_cast<int>(c & 0xFFu), static_cast<int>(c >> 8u & 0xFFu), static_cast<int>(c >> 16u & 0xFFu))) ++n;
                }
            }
            return n;
        };
        const auto pack = [](int r, int g, int b) { return g > 100 && r < 8 && b < 8; };
        const auto flame = [](int r, int g, int b) { return r > 60 && r > g && g >= b; };
        constexpr int kAll = 96 * 96;
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do {
            flip();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        } while (count(pack) != kAll && std::chrono::steady_clock::now() < give_up);
        MHF_CHECK(count(pack) == kAll); // Original: the pack's
        live.fire = true;
        for (int i = 0; i < 3; ++i) flip();
        std::printf("enhanced: %d of the pack's, %d of the flame's of %d pixels\n", count(pack), count(flame), kAll);
        if (kind == fire::Kind::Flames) MHF_CHECK(count(pack) == 0 && count(flame) > kAll / 20);
        else MHF_CHECK(count(pack) == kAll);
        live.fire = false;
        for (int i = 0; i < 2; ++i) flip();
        MHF_CHECK(count(pack) == kAll);
    }
    fire::stand_in = {};
}

// For an HDR display (Context::hdr) a picture says in its alpha what glows in it (1 less it): the flame's hot parts, not what the
// game's 2D covers of them, in the flip's own picture and in those in between. The colours are what they are without HDR.
void exercise_glow(mhf::psp::vk::Context &context) {
    using namespace mhf::psp;
    constexpr std::uint32_t kFire = 0x08204000u, kDark = 0x08205000u;
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    fill(memory, kFire, 32u * 32u / 8u, 0x11111111u);
    fill(memory, kDark, 16u * 16u, kBlue);
    std::uint32_t palette[16];
    for (std::uint32_t &c : palette) c = kGrey;
    std::memcpy(memory.raw_pointer(kClut, sizeof palette), palette, sizeof palette);
    fire::stand_in = {fire::picture_hash(std::vector<std::uint32_t>(32u * 32u, kGrey)), fire::Kind::Flames};
    const bool had = context.hdr;
#if defined(_WIN32)
    _putenv_s("MHF_VK_DUMP_EVEN", "1");
#else
    setenv("MHF_VK_DUMP_EVEN", "1", 1); // the pictures in between at the same moments every time
#endif
    for (const int fps : {30, 60}) {
        std::vector<std::uint32_t> pictures[2];
        for (const bool hdr : {false, true}) {
            context.hdr = hdr;
            auto view = vk::ViewTarget::create(context, 480, 272);
            LiveSettings live;
            live.fire = true;
            auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, nullptr, &live, fps);
            MHF_CHECK(view != nullptr && backend != nullptr);
            if (!view || !backend) break;
            Scene scene(memory, *backend);
            const Texture blue{kDark, 3, 4, 4, 16}, burning{kFire, 4, 5, 5, 32};
            // The flame from 100 to 200 each way, and the 2D over its left half.
            const auto flip = [&](bool burns) {
                scene.clear();
                if (burns) scene.fire_sheet(burning);
                scene.state(blue);
                scene.sprite(60, 60, 150, 240, 16, 16);
                backend->flush();
                backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            };
            std::uint32_t w = 0, h = 0;
            const auto glowing = [&](const std::vector<std::uint32_t> &picture, std::uint32_t from, std::uint32_t to) {
                int n = 0;
                for (std::uint32_t y = 0; y < 272; ++y) {
                    for (std::uint32_t x = from; x < to; ++x) n += (picture[y * 480u + x] >> 24u) < 250u ? 1 : 0;
                }
                return n;
            };
            for (int i = 0; i < 6; ++i) flip(true);
            std::vector<std::uint32_t> &own = pictures[hdr ? 1 : 0];
            if (fps == 30) {
                MHF_CHECK(view->read(own, w, h) && w == 480u && h == 272u);
            } else { // each picture of the flip: the one in between and its own
                int made = 0;
                while (made < 10 && backend->next_wakeup()) {
                    backend->tick();
                    ++made;
                    MHF_CHECK(view->read(own, w, h) && w == 480u && h == 272u);
                    if (own.size() == 480u * 272u && hdr) MHF_CHECK(glowing(own, 0, 150) == 0 && glowing(own, 150, 480) > 100);
                }
                std::printf("%d pictures of a flip at %d fps\n", made, fps);
                MHF_CHECK(made == 2);
            }
            if (own.size() != 480u * 272u) break;
            std::printf("%d fps, HDR %s: %d pixels glow, %d under the 2D\n", fps, hdr ? "on" : "off", glowing(own, 150, 480), glowing(own, 0, 150));
            MHF_CHECK(glowing(own, 0, 150) == 0);
            MHF_CHECK(hdr ? glowing(own, 150, 480) > 100 : glowing(own, 150, 480) == 0);
            // Split screen: the compositor hands on what glows, once, and nothing for a picture that came from memory, whose alpha
            // says nothing.
            if (hdr && fps == 30) {
                auto other = vk::ViewTarget::create(context, 480, 272), both = vk::ViewTarget::create(context, 480, 544);
                const std::vector<std::uint32_t> still(480u * 272u, 0x40102030u);
                MHF_CHECK(other != nullptr && both != nullptr && other->show(still.data(), 480, 272, 480));
                vk::Compositor::Options options;
                options.border = 0;
                auto compositor = vk::Compositor::create(context, *both, {view.get(), other.get()}, options);
                MHF_CHECK(compositor != nullptr && compositor->compose());
                compositor.reset();
                std::vector<std::uint32_t> window;
                MHF_CHECK(both->read(window, w, h) && w == 480u && h == 544u);
                if (window.size() == 480u * 544u) {
                    MHF_CHECK(std::equal(own.begin(), own.end(), window.begin()));
                    MHF_CHECK(std::all_of(window.begin() + 480 * 272, window.end(), [](std::uint32_t c) { return c == 0xFF102030u; }));
                }
            }
            for (int i = 0; i < 3; ++i) flip(false);
            std::vector<std::uint32_t> out;
            while (backend->next_wakeup()) backend->tick();
            MHF_CHECK(view->read(out, w, h) && glowing(out, 0, 480) == 0); // the fire went out
        }
        int differ = 0;
        for (std::size_t i = 0; i < pictures[0].size() && i < pictures[1].size(); ++i) {
            differ += ((pictures[0][i] ^ pictures[1][i]) & 0xFFFFFFu) != 0 ? 1 : 0;
        }
        MHF_CHECK(differ == 0);
    }
    context.hdr = had;
#if defined(_WIN32)
    _putenv_s("MHF_VK_DUMP_EVEN", "");
#else
    unsetenv("MHF_VK_DUMP_EVEN");
#endif
    fire::stand_in = {};
}

// The light the game's effects add glows too (hdr_effects.hpp): not what the 2D covers of it, not what is blended by its alpha, not the
// map's own light, there since the zone's first pictures. The same in the pictures in between, and the colours as without HDR.
void exercise_effects(mhf::psp::vk::Context &context) {
    using namespace mhf::psp;
    constexpr std::uint32_t kLight = 0x08204000u, kDark = 0x08205000u, kWater = 0x08206000u, kFaint = 0x08207000u;
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    fill(memory, kLight, 16u * 16u, 0xFFE0F0FFu);
    fill(memory, kDark, 16u * 16u, kBlue);
    fill(memory, kWater, 16u * 16u, 0xFFFFF0E0u);
    fill(memory, kFaint, 16u * 16u, 0xFF101010u);
    const bool had = context.hdr;
#if defined(_WIN32)
    _putenv_s("MHF_VK_DUMP_EVEN", "1");
#else
    setenv("MHF_VK_DUMP_EVEN", "1", 1);
#endif
    for (const int fps : {30, 60}) {
        std::vector<std::uint32_t> pictures[2];
        for (const bool hdr : {false, true}) {
            context.hdr = hdr;
            auto view = vk::ViewTarget::create(context, 480, 272);
            LiveSettings live;
            auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, nullptr, &live, fps);
            MHF_CHECK(view != nullptr && backend != nullptr);
            if (!view || !backend) break;
            Scene scene(memory, *backend);
            const Texture blue{kDark, 3, 4, 4, 16}, light{kLight, 3, 4, 4, 16}, water{kWater, 3, 4, 4, 16}, faint{kFaint, 3, 4, 4, 16};
            enum class What { Nothing, Light, Blended, Faint, Hidden };
            // The map's water from 250 to 350, the effect from 100 to 200, and the 2D over the effect's left half.
            const auto flip = [&](What what) {
                scene.clear();
                scene.fire_sheet(water, 6, 0x0A2u, 250.0f);
                if (what == What::Light) scene.fire_sheet(light, 7);
                if (what == What::Blended) scene.fire_sheet(light, 7, 0x032u);
                if (what == What::Faint) scene.fire_sheet(faint, 7);
                if (what == What::Hidden) { // behind a wall in front of all of it but the right 20 (the sheet covers it as an opaque one would)
                    scene.depth(true, true);
                    scene.z = 9000.0f;
                    scene.fire_sheet(blue, 3, 0x0A2u, 80.0f);
                    scene.depth(true, false);
                    scene.z = 1920.0f;
                    scene.fire_sheet(light, 7);
                    scene.depth(false, false);
                }
                scene.state(blue);
                scene.sprite(60, 60, 150, 240, 16, 16);
                backend->flush();
                backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
            };
            const auto glowing = [](const std::vector<std::uint32_t> &picture, std::uint32_t from, std::uint32_t to) {
                int n = 0;
                for (std::uint32_t y = 0; y < 272; ++y) {
                    for (std::uint32_t x = from; x < to; ++x) n += (picture[y * 480u + x] >> 24u) < 250u ? 1 : 0;
                }
                return n;
            };
            std::uint32_t w = 0, h = 0;
            // Every picture of the last flip: the one in between, where there is one, and its own.
            const auto each = [&](const std::function<void(const std::vector<std::uint32_t> &)> &look) {
                std::vector<std::uint32_t> picture;
                int made = 0;
                const auto one = [&] {
                    MHF_CHECK(view->read(picture, w, h) && picture.size() == 480u * 272u);
                    if (picture.size() == 480u * 272u) look(picture);
                };
                if (fps == 30) return one();
                for (; made < 10 && backend->next_wakeup(); ++made) {
                    backend->tick();
                    one();
                }
                MHF_CHECK(made == 2);
            };
            for (int i = 0; i < 25; ++i) flip(What::Nothing);
            for (int i = 0; i < 4; ++i) flip(What::Light);
            each([&](const std::vector<std::uint32_t> &p) {
                std::printf("%d fps, HDR %s: effect %d, under the 2D %d, water %d; alpha %u\n", fps, hdr ? "on" : "off", glowing(p, 150, 240),
                            glowing(p, 0, 150), glowing(p, 240, 480), p[150u * 480u + 175u] >> 24u);
                MHF_CHECK(glowing(p, 0, 150) == 0 && glowing(p, 240, 480) == 0);
                MHF_CHECK(hdr ? glowing(p, 150, 240) > 4500 : glowing(p, 150, 240) == 0);
                // As far as an effect may (600 of 800 nits: two thirds of the way from white).
                if (hdr) MHF_CHECK((p[150u * 480u + 175u] >> 24u) >= 83u && (p[150u * 480u + 175u] >> 24u) <= 88u);
                pictures[hdr ? 1 : 0].insert(pictures[hdr ? 1 : 0].end(), p.begin(), p.end());
            });
            for (int i = 0; i < 3; ++i) flip(What::Hidden);
            each([&](const std::vector<std::uint32_t> &p) {
                MHF_CHECK(glowing(p, 0, 179) == 0);
                MHF_CHECK(hdr ? glowing(p, 181, 240) > 1700 : glowing(p, 181, 240) == 0);
            });
            for (const What what : {What::Blended, What::Faint, What::Nothing}) {
                for (int i = 0; i < 3; ++i) flip(what);
                each([&](const std::vector<std::uint32_t> &p) { MHF_CHECK(glowing(p, 0, 480) == 0); });
            }
        }
        int differ = pictures[0].size() == pictures[1].size() && !pictures[0].empty() ? 0 : 1;
        for (std::size_t i = 0; i < pictures[0].size() && i < pictures[1].size(); ++i) differ += ((pictures[0][i] ^ pictures[1][i]) & 0xFFFFFFu) != 0 ? 1 : 0;
        MHF_CHECK(differ == 0);
    }
    context.hdr = had;
#if defined(_WIN32)
    _putenv_s("MHF_VK_DUMP_EVEN", "");
#else
    unsetenv("MHF_VK_DUMP_EVEN");
#endif
}

#endif

fs::path scratch_folder() {
    std::error_code ec;
    return fs::temp_directory_path(ec) /
           ("mhf_test_texture_pack_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}

} // namespace

#if defined(MHF_TEST_OPENGL)

int main() {
    // The targets go back into VRAM after every list.
#if defined(_WIN32)
    _putenv_s("MHF_GL_READBACK", "1");
#else
    setenv("MHF_GL_READBACK", "1", 1);
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("SDL video unavailable: %s\n", SDL_GetError());
        return kSkipCode;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window *window = SDL_CreateWindow("test_texture_pack_gl", 480, 272, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (window == nullptr) {
        std::printf("OpenGL window unavailable: %s\n", SDL_GetError());
        SDL_Quit();
        return kSkipCode;
    }
    bool started = true;
    const fs::path scratch = scratch_folder();
    const int result = exercise([&](psprecomp::GuestMemory &memory, mhf::psp::LiveSettings &live) {
        auto backend = mhf::psp::make_gl_backend(window, 1, memory, mhf::psp::TextureFilter::Auto, nullptr, 30, &live);
        started = backend != nullptr;
        return backend;
    }, scratch);
    std::error_code ec;
    fs::remove_all(scratch, ec);
    SDL_DestroyWindow(window);
    SDL_Quit();
    if (!started) {
        std::printf("no OpenGL 3.3: skipped\n");
        return kSkipCode;
    }
    return result;
}

#else

int main() {
    // The targets go back into VRAM after every list (read once, when the renderer first needs it).
#if defined(_WIN32)
    _putenv_s("MHF_VK_READBACK", "1");
#else
    setenv("MHF_VK_READBACK", "1", 1);
#endif
    mhf::host::SdlHost host;
    mhf::host::HostOptions options;
    options.title = "test_texture_pack_vk";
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
    const fs::path scratch = scratch_folder();
    const auto make = [&](psprecomp::GuestMemory &memory, mhf::psp::LiveSettings &live) {
        return mhf::psp::make_vulkan_backend(*context, nullptr, 1, memory, mhf::psp::TextureFilter::Auto, nullptr, &live);
    };
    exercise_fire(make, scratch);
    exercise_glow(*context);
    exercise_effects(*context);
    const int result = exercise(make, scratch);
    std::error_code ec;
    fs::remove_all(scratch, ec);
    return result;
}

#endif
