// SMAA and the in-game menu's blurred background with the Vulkan renderer (issue #216), as the OpenGL renderer does
// them. SMAA: a 3D triangle with slanted edges over a 3D background, then 2D over it. Without SMAA every pixel is the
// triangle's colour or the background's; with it, pixels along the slanted edges take some of both, the 2D drawn after
// the 3D keeps its hard edges, and in-between pictures of frame interpolation are smoothed too. The blur: with the menu
// open, the picture fills the whole view (cropped to its shape, not stretched), blurred and darkened. Made-up draws;
// the targets are read back into VRAM (MHF_VK_READBACK), the views with ViewTarget::read (lavapipe in CI, SDL's
// offscreen video driver). Exits with code 77 (CTest SKIP_RETURN_CODE) only when there is no Vulkan.

#include "check.hpp"
#include "ge.hpp"
#include "host/sdl_host.hpp"
#include "vk_backend.hpp"
#include "vk_view.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

namespace {

constexpr int kSkipCode = 77;
constexpr std::uint32_t kList = 0x08100000u; // a display list that only sets the state, in user memory
constexpr std::uint32_t kGreen = 0xFF00FF00u, kRed = 0xFF0000FFu, kBlue = 0xFFFF0000u, kBlack = 0xFF000000u;

using mhf::psp::gpu::DrawInfo;
using mhf::psp::gpu::Vertex;

Vertex vertex(float x, float y, std::uint32_t abgr) {
    Vertex v;
    v.x = x;
    v.y = y;
    v.z = 0.0f;
    v.w = 1.0f;
    v.has_world = false;
    v.r = static_cast<float>(abgr & 0xFFu);
    v.g = static_cast<float>((abgr >> 8u) & 0xFFu);
    v.b = static_cast<float>((abgr >> 16u) & 0xFFu);
    v.a = 255.0f;
    return v;
}

int channel(std::uint32_t c, int i) { return static_cast<int>((c >> (8 * i)) & 0xFFu); }

class Scene {
public:
    Scene(psprecomp::GuestMemory &memory, mhf::psp::gpu::Backend &backend) : memory_(memory), ge_(memory), backend_(backend) {}

    // The framebuffer at the start of VRAM (8888, rows of 512), the whole screen in the scissor, untextured, nothing
    // tested or blended; `through`: 2D (screen coordinates) or 3D; `clear`: clear mode, for the colours.
    void state(bool through, bool clear = false) {
        const std::uint32_t words[] = {
            0x9Cu << 24u,                                 // framebuffer at VRAM 0
            (0x9Du << 24u) | 512u,                        // a row of 512
            (0xD2u << 24u) | 3u,                          // 8888
            (0xD4u << 24u),                               // scissor from 0,0
            (0xD5u << 24u) | 479u | (271u << 10u),        // to 479,271
            (0x12u << 24u) | (through ? 1u << 23u : 0u),  // vertex type
            (0xD3u << 24u) | (clear ? 0x101u : 0u),       // clear mode
            0x0Cu << 24u,                                 // END
        };
        std::memcpy(memory_.raw_pointer(kList, sizeof words), words, sizeof words);
        ge_.run(kList, 0, {});
    }
    void triangle(const Vertex &a, const Vertex &b, const Vertex &c) {
        backend_.draw_started(DrawInfo{});
        backend_.triangle(ge_, a, b, c);
    }
    void quad(float x1, float y1, float x2, float y2, std::uint32_t color) {
        backend_.draw_started(DrawInfo{});
        backend_.triangle(ge_, vertex(x1, y1, color), vertex(x2, y1, color), vertex(x1, y2, color));
        backend_.triangle(ge_, vertex(x2, y1, color), vertex(x2, y2, color), vertex(x1, y2, color));
    }
    void sprite(float x1, float y1, float x2, float y2, std::uint32_t color) {
        DrawInfo info;
        info.through = true;
        backend_.draw_started(info);
        backend_.sprite(ge_, vertex(x1, y1, color), vertex(x2, y2, color));
    }
    // A 3D picture: a black background and a green triangle with two slanted edges; then a red 2D square at `x`.
    void picture(float x) {
        state(false);
        quad(0, 0, 480, 272, kBlack);
        triangle(vertex(40, 20, kGreen), vertex(440, 60, kGreen), vertex(40, 250, kGreen));
        state(true);
        sprite(x, 180, x + 40, 220, kRed);
    }
    [[nodiscard]] std::uint32_t vram(std::uint32_t x, std::uint32_t y) const {
        std::uint32_t c = 0;
        std::memcpy(&c, memory_.raw_pointer(psprecomp::GuestMemory::kVramPhysicalBase + (y * 512u + x) * 4u, 4), 4);
        return c | 0xFF000000u;
    }

private:
    psprecomp::GuestMemory &memory_;
    mhf::psp::gpu::Ge ge_;
    mhf::psp::gpu::Backend &backend_;
};

// Pixels in the 3D part of a picture (left of the 2D square) that are neither the triangle's green nor the background's
// black: those SMAA blended.
template <typename Pixel> int blended(Pixel pixel) {
    int count = 0;
    for (std::uint32_t y = 0; y < 272; ++y) {
        for (std::uint32_t x = 0; x < 360; ++x) {
            const std::uint32_t c = pixel(x, y) | 0xFF000000u;
            if (c != kGreen && c != kBlack) ++count;
        }
    }
    return count;
}

void check_smaa(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    LiveSettings live;
    auto backend = make_vulkan_backend(context, nullptr, 1, memory, TextureFilter::Auto, nullptr, &live);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    const auto in_vram = [&](std::uint32_t x, std::uint32_t y) { return scene.vram(x, y); };
    const auto flip = [&] { backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3); };

    // Off: hard edges.
    scene.picture(380);
    backend->flush();
    const int off = blended(in_vram);
    std::printf("SMAA off: %d blended pixels\n", off);
    MHF_CHECK(off == 0);
    flip();

    // On: the slanted edges are smoothed, the rest is left as it was, and the 2D after the 3D keeps its hard edges.
    live.smaa = true;
    scene.picture(380);
    backend->flush();
    const int on = blended(in_vram);
    std::printf("SMAA on: %d blended pixels\n", on);
    MHF_CHECK(on > 200);
    MHF_CHECK(scene.vram(60, 120) == kGreen && scene.vram(470, 20) == kBlack && scene.vram(300, 250) == kBlack);
    // On the triangle's long edge (from 440,60 to 40,250): a pixel crossed by it is part green, part black.
    bool mixed = false;
    for (std::uint32_t y = 100; y < 110; ++y) {
        for (std::uint32_t x = 330; x < 360; ++x) {
            const std::uint32_t c = scene.vram(x, y);
            if (channel(c, 1) > 20 && channel(c, 1) < 235 && channel(c, 0) == 0 && channel(c, 2) == 0) mixed = true;
        }
    }
    MHF_CHECK(mixed);
    MHF_CHECK(scene.vram(380, 200) == kRed && scene.vram(379, 200) == kBlack && scene.vram(419, 200) == kRed &&
              scene.vram(420, 200) == kBlack && scene.vram(400, 180) == kRed && scene.vram(400, 179) == kBlack);
    flip();

    // A picture whose 3D no 2D follows gets its SMAA when it is shown (read back with the next flip's first draw, a
    // small square in a corner).
    scene.state(false);
    scene.quad(0, 0, 480, 272, kBlack);
    scene.triangle(vertex(40, 20, kGreen), vertex(440, 60, kGreen), vertex(40, 250, kGreen));
    backend->flush();
    MHF_CHECK(blended(in_vram) == 0);
    flip();
    scene.state(true);
    scene.sprite(470, 2, 474, 6, kRed);
    backend->flush();
    MHF_CHECK(blended(in_vram) > 200);
    flip();

    // MHF_TEST_POST_DUMP=<file>: a picture full of edges in all directions, smoothed, for comparing two builds.
    if (const char *path = std::getenv("MHF_TEST_POST_DUMP"); path != nullptr) {
        scene.state(false);
        scene.quad(0, 0, 480, 272, kBlack);
        std::uint32_t seed = 1;
        const auto next = [&](std::uint32_t below) { return static_cast<float>((seed = seed * 1664525u + 1013904223u) / 65536u % below); };
        for (int i = 0; i < 300; ++i) {
            const std::uint32_t color = 0xFF000000u | static_cast<std::uint32_t>(next(256)) | static_cast<std::uint32_t>(next(256)) << 8u | static_cast<std::uint32_t>(next(256)) << 16u;
            const float x = next(480), y = next(272);
            scene.triangle(vertex(x, y, color), vertex(x + next(90) - 45, y + next(90) - 45, color), vertex(x + next(90) - 45, y + next(90) - 45, color));
        }
        scene.state(true);
        scene.sprite(470, 2, 474, 6, kRed);
        backend->flush();
        if (std::FILE *f = std::fopen(path, "wb"); f != nullptr) {
            for (std::uint32_t y = 0; y < 272; ++y) {
                for (std::uint32_t x = 0; x < 480; ++x) {
                    const std::uint32_t c = scene.vram(x, y);
                    std::fwrite(&c, 4, 1, f);
                }
            }
            std::fclose(f);
        }
        flip();
    }

    // Off again: hard edges again.
    live.smaa = false;
    scene.picture(380);
    backend->flush();
    MHF_CHECK(blended(in_vram) == 0);
    flip();
}

// Frame interpolation at 60 fps into a view of the PSP's size: the 2D square moves 10 pixels to and fro from flip to
// flip, so a picture with it halfway (its left edge at 385) is one made in between. Those are smoothed too.
void check_smaa_between(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    LiveSettings live;
    live.smaa = true;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, nullptr, &live, 60);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    int between = 0, smoothed = 0;
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    for (int i = 0; i < 10; ++i) {
        scene.picture(i % 2 == 0 ? 380.0f : 390.0f);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        bool looked = false;
        while (backend->next_wakeup()) {
            backend->tick();
            if (!looked && view->read(picture, w, h) && w == 480u && h == 272u) {
                looked = true;
                const auto at = [&](std::uint32_t x, std::uint32_t y) { return picture[y * w + x]; };
                if ((at(384, 200) | 0xFF000000u) == kBlack && (at(386, 200) | 0xFF000000u) == kRed) {
                    ++between;
                    const int count = blended(at);
                    if (count > 200) ++smoothed;
                    else std::printf("an in-between picture with %d blended pixels\n", count);
                }
            }
        }
    }
    std::printf("in-between pictures looked at: %d, smoothed: %d\n", between, smoothed);
    MHF_CHECK(between > 0);
    MHF_CHECK(smoothed == between);
}

// The menu's background in a view of 2:1, wider than the picture: left half green, right half red, a blue band over the
// top 10 rows (cropped away with the picture's top and bottom).
void check_blur(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 544, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    OverlayImage overlay;
    LiveSettings live;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, &overlay, &live);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    const auto show = [&](bool menu) {
        {
            std::lock_guard lock(overlay.mutex);
            overlay.continuous = menu;
            ++overlay.generation;
        }
        scene.state(false);
        scene.quad(0, 0, 240, 272, kGreen);
        scene.quad(240, 0, 480, 272, kRed);
        scene.quad(0, 0, 480, 10, kBlue);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        return view->read(picture, w, h) && w == 544u && h == 272u;
    };
    const auto at = [&](std::uint32_t x, std::uint32_t y) { return picture[y * w + x]; };

    // Closed: the picture as it is, its halves meeting sharply, with its own edges' colours, darker, beside it.
    MHF_CHECK(show(false));
    if (w == 544u && h == 272u) {
        const std::uint32_t left = at(2, 136), right = at(541, 136);
        std::printf("beside it: left %08x, right %08x\n", left, right);
        MHF_CHECK(channel(left, 1) > 60 && channel(left, 1) < 240 && channel(left, 0) < 10 && channel(left, 2) < 10);
        MHF_CHECK(channel(right, 0) > 60 && channel(right, 0) < 240 && channel(right, 1) < 10 && channel(right, 2) < 10);
        MHF_CHECK((at(40, 136) | 0xFF000000u) == kGreen && (at(500, 136) | 0xFF000000u) == kRed);
        MHF_CHECK((at(270, 136) | 0xFF000000u) == kGreen && (at(274, 136) | 0xFF000000u) == kRed);
        MHF_CHECK(channel(at(272, 4), 2) > 200); // the blue band
    }

    // Open: the whole view, darkened (green at 55%), the halves blurred into each other, the band cropped away.
    MHF_CHECK(show(true));
    if (w == 544u && h == 272u) {
        const std::uint32_t left = at(2, 136), right = at(541, 136), middle = at(272, 136), top = at(100, 1);
        std::printf("blurred: left %08x, right %08x, middle %08x, top %08x\n", left, right, middle, top);
        MHF_CHECK(channel(left, 1) > 120 && channel(left, 1) < 160 && channel(left, 0) < 10);
        MHF_CHECK(channel(right, 0) > 120 && channel(right, 0) < 160 && channel(right, 1) < 10);
        MHF_CHECK(channel(middle, 0) > 30 && channel(middle, 1) > 30);
        MHF_CHECK(channel(top, 2) < 40 && channel(top, 1) > 100);
    }

    // Closed again: sharp.
    MHF_CHECK(show(false));
    if (w == 544u && h == 272u) MHF_CHECK(channel(at(2, 136), 0) < 10 && (at(270, 136) | 0xFF000000u) == kGreen);
}

// One black flip between two pictures (HudLayout::cut_to_black): the last picture stays for it, and for no more than it.
void check_black_flip(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory, int fps) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, 480, 272);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    OverlayImage overlay;
    LiveSettings live;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, &overlay, &live, fps);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    const auto flip = [&](std::uint32_t colour) { // 0: only cleared to black
        scene.state(true, true);
        scene.sprite(0, 0, 480, 272, kBlack);
        scene.state(true);
        if (colour != 0) scene.sprite(0, 0, 480, 272, colour);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        for (int i = 0; fps > 30 && i < 8; ++i) backend->tick(); // the pictures in between and its own
        std::vector<std::uint32_t> picture;
        std::uint32_t w = 0, h = 0;
        return view->read(picture, w, h) && w == 480u && h == 272u ? picture[136u * w + 240u] | 0xFF000000u : 0u;
    };
    for (int i = 0; i < 3; ++i) flip(kGreen);
    const std::uint32_t held = flip(0);
    std::printf("black flip at %d fps: %08x shown\n", fps, held);
    MHF_CHECK(held == kGreen);
    flip(kRed);
    MHF_CHECK(flip(kRed) == kRed);
    flip(0);
    flip(0);
    MHF_CHECK(flip(0) == kBlack);
}

// Beside a picture that does not fill the view (VulkanBackend::sides): its edges' colours run on, nothing further in shows up
// there, and they come and go with the picture.
void check_sides(mhf::psp::vk::Context &context, psprecomp::GuestMemory &memory, std::uint32_t width, std::uint32_t height) {
    using namespace mhf::psp;
    auto view = vk::ViewTarget::create(context, width, height);
    MHF_CHECK(view != nullptr);
    if (!view) return;
    OverlayImage overlay;
    LiveSettings live;
    auto backend = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, &overlay, &live);
    MHF_CHECK(backend != nullptr);
    if (!backend) return;
    Scene scene(memory, *backend);
    std::vector<std::uint32_t> picture;
    std::uint32_t w = 0, h = 0;
    const bool upright = height * 480u > width * 272u;
    const auto show = [&](std::uint32_t colour, bool window) {
        scene.state(false);
        scene.quad(0, 0, 480, 272, colour);
        if (window) scene.quad(16, 16, 464, 256, kRed); // a window with text, close to every edge
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        return view->read(picture, w, h) && w == width && h == height;
    };
    // The brightest and darkest of a channel in what is beside the picture, its outermost pixels at the seam left out.
    const auto range = [&](int c) {
        const std::uint32_t used = upright ? width * 272u / 480u : height * 480u / 272u;
        const std::uint32_t side = ((upright ? height : width) - used) / 2u - 2u;
        std::pair<int, int> r{255, 0};
        for (std::uint32_t y = 0; y < (upright ? side : height); ++y) {
            for (std::uint32_t x = 0; x < (upright ? width : side); ++x) {
                const int v = static_cast<int>(channel(picture[y * w + x], c));
                r = {std::min(r.first, v), std::max(r.second, v)};
            }
        }
        return r;
    };
    MHF_CHECK(show(kGreen, true));
    if (w != width || h != height) return;
    const auto bright = range(1);
    std::printf("beside it, %ux%u: green %d to %d, red up to %d\n", width, height, bright.first, bright.second, range(0).second);
    MHF_CHECK(bright.first > 60 && range(0).second < 10); // at once, without the window
    for (int i = 0; i < 4; ++i) { // the same picture: nothing moves
        MHF_CHECK(show(kGreen, i % 2 == 0));
        MHF_CHECK(std::abs(range(1).first - bright.first) <= 2 && std::abs(range(1).second - bright.second) <= 2);
    }
    MHF_CHECK(show(kBlack, false) && range(1).second <= 2); // the game fades to black: all of it is black, not a picture later
    MHF_CHECK(show(kGreen, false) && range(1).first > 40);  // and back
}

} // namespace

int main() {
    // The targets go back into VRAM after every list (read once, when the renderer first needs it).
#if defined(_WIN32)
    _putenv_s("MHF_VK_READBACK", "1");
    _putenv_s("MHF_VK_DUMP_EVEN", "1"); // every in-between picture, however busy the machine
#else
    setenv("MHF_VK_READBACK", "1", 1);
    setenv("MHF_VK_DUMP_EVEN", "1", 1); // every in-between picture, however busy the machine
#endif
    mhf::host::SdlHost host;
    mhf::host::HostOptions options;
    options.title = "test_post_vk";
    options.hidden = true;
    options.width = 480;
    options.height = 272;
    options.scale = 1;
    options.vulkan = true;
    mhf::host::VulkanWindow window;
    if (!host.open(options) || !host.vulkan_window(window)) {
        std::printf("no Vulkan loader: skipped\n");
        return kSkipCode;
    }
    mhf::psp::vk::WindowHooks hooks;
    hooks.get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(window.get_instance_proc_addr);
    hooks.instance_extensions = window.instance_extensions;
    hooks.create_surface = [create = window.create_surface](VkInstance instance, VkSurfaceKHR &surface) {
        return create(instance, &surface);
    };
    auto context = mhf::psp::vk::Context::create(hooks);
    if (!context) {
        std::printf("no Vulkan 1.1 device that can show pictures in the window: skipped\n");
        return kSkipCode;
    }
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    check_smaa(*context, memory);
    check_smaa_between(*context, memory);
    check_blur(*context, memory);
    check_black_flip(*context, memory, 30);
    check_black_flip(*context, memory, 60);
    check_sides(*context, memory, 960, 272);
    check_sides(*context, memory, 480, 480);
    return mhf::test::finish("SMAA and the menu's blur, Vulkan");
}
