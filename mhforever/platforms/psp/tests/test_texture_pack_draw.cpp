// Texture packs and HD text as both GPU renderers draw them (frontend/texture_replacer.hpp, frontend/hd_text.hpp): built
// as test_texture_pack_gl (OpenGL) and test_texture_pack_vk (Vulkan, issue #216), the same checks. A made-up pack in a folder of its own replaces a made-up
// texture: the game's texture is drawn until the pack's image is decoded, then the image, also with the mip levels made
// here; the menu's switch turns the pack off and on again. A second pack, as MHForever's built-in textures, replaces
// another. A page of text with two glyphs the runtime noted is drawn at eight times its size (the glyphs from their
// coverage, not from the game's texels), and drawn again where the game's page changed. The targets are read back into
// VRAM (MHF_GL_READBACK, MHF_VK_READBACK). No game data: every texture and image is made here. Runs off screen in CI
// (SDL's offscreen video driver, Mesa's llvmpipe and lavapipe); exits with code 77 (CTest SKIP_RETURN_CODE) only when
// there is no OpenGL 3.3 or no Vulkan.

#include "check.hpp"
#include "ge.hpp"
#include "mhf/psp/font_glyphs.hpp"
#include "texture_images.hpp"
#include "texture_pack.hpp"
#if defined(MHF_TEST_OPENGL)
#include "gl_backend.hpp"

#include <SDL3/SDL.h>
#else
#include "host/sdl_host.hpp"
#include "vk_backend.hpp"
#endif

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
    [[nodiscard]] std::uint32_t vram(std::uint32_t x, std::uint32_t y) const {
        std::uint32_t c = 0;
        std::memcpy(&c, memory_.raw_pointer(psprecomp::GuestMemory::kVramPhysicalBase + (y * 512u + x) * 4u, 4), 4);
        return c;
    }

private:
    psprecomp::GuestMemory &memory_;
    mhf::psp::gpu::Ge ge_;
    mhf::psp::gpu::Backend &backend_;
};

void fill(psprecomp::GuestMemory &memory, std::uint32_t address, std::uint32_t words, std::uint32_t value) {
    auto *p = memory.raw_pointer(address, words * 4u);
    for (std::uint32_t i = 0; i < words; ++i) std::memcpy(p + i * 4u, &value, 4);
}

// A pack in `folder` whose textures.ini names `image` (a size x size PNG of `colour`) for the 16x16 8888 texture at
// `address`, keyed as the renderer keys it (the quick hash).
void make_pack(psprecomp::GuestMemory &memory, const fs::path &folder, std::uint32_t address, std::uint32_t size,
               std::uint32_t colour) {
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
}

using MakeBackend = std::function<std::unique_ptr<mhf::psp::gpu::Backend>(psprecomp::GuestMemory &, mhf::psp::LiveSettings &)>;

int exercise(const MakeBackend &make_backend, const fs::path &scratch) {
    using namespace mhf::psp;
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    fill(memory, kTexture, 16u * 16u, kRed);
    fill(memory, kOther, 16u * 16u, kBlue);
    make_pack(memory, scratch / "pack", kTexture, 64, kGreen);
    make_pack(memory, scratch / "builtin", kOther, 32, kYellow);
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
    // With mip levels made here: the same colour at its size and a quarter of it.
    live.texture_pack_mipmaps = true;
    MHF_CHECK(until([&] { return scene.vram(132, 132) == kGreen && scene.vram(204, 104) == kGreen; }));
    live.texture_pack_anisotropy = 4;
    MHF_CHECK(until([&] { return scene.vram(204, 104) == kGreen; }));
    backend.reset();
    font_glyphs::forget(memory);
    return mhf::test::finish(kSuite);
}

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
    const int result = exercise([&](psprecomp::GuestMemory &memory, mhf::psp::LiveSettings &live) {
        return mhf::psp::make_vulkan_backend(*context, nullptr, 1, memory, mhf::psp::TextureFilter::Auto, nullptr, &live);
    }, scratch);
    std::error_code ec;
    fs::remove_all(scratch, ec);
    return result;
}

#endif
