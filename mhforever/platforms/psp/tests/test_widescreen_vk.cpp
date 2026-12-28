// Widescreen and the HUD size with the Vulkan renderer (issue #216), as the OpenGL renderer does them
// (frontend/hud_layout.hpp): in a window wider than the PSP's screen, a picture with 3D in it is stretched to the window
// and the 2D drawn over it is narrowed so it keeps its shape, the clock's corner toward the left edge; a picture without
// 3D keeps the PSP's shape; at a smaller HUD size the quest HUD shrinks into its corner. In split screen each player's
// view has its own shape, and the in-between pictures of frame interpolation are shown at it too. The targets
// are read back into VRAM (MHF_VK_READBACK) and the window from the swapchain, where the driver allows it. Made-up draws
// in a window of 2:1 (lavapipe in CI, SDL's offscreen video driver); exits with code 77 (CTest SKIP_RETURN_CODE) only
// when there is no Vulkan.

#include "check.hpp"
#include "ge.hpp"
#include "host/sdl_host.hpp"
#include "vk_backend.hpp"
#include "vk_view.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr int kSkipCode = 77;
constexpr std::uint32_t kList = 0x08100000u; // a display list that only sets the state, in user memory
constexpr std::uint32_t kGreen = 0xFF00FF00u, kRed = 0xFF0000FFu, kBlue = 0xFFFF0000u;

using mhf::psp::gpu::DrawInfo;
using mhf::psp::gpu::Vertex;

Vertex vertex(float x, float y, std::uint32_t abgr) {
    Vertex v;
    v.x = x;
    v.y = y;
    v.z = 0.0f;
    v.w = 1.0f;
    v.r = static_cast<float>(abgr & 0xFFu);
    v.g = static_cast<float>((abgr >> 8u) & 0xFFu);
    v.b = static_cast<float>((abgr >> 16u) & 0xFFu);
    v.a = 255.0f;
    return v;
}

class Scene {
public:
    Scene(psprecomp::GuestMemory &memory, mhf::psp::gpu::Backend &backend) : memory_(memory), ge_(memory), backend_(backend) {}

    // The framebuffer at the start of VRAM (8888, rows of 512), the whole screen in the scissor, untextured, nothing
    // tested or blended; `through`: 2D (screen coordinates) or 3D.
    void state(bool through) {
        const std::uint32_t words[] = {
            0x9Cu << 24u,                                 // framebuffer at VRAM 0
            (0x9Du << 24u) | 512u,                        // a row of 512
            (0xD2u << 24u) | 3u,                          // 8888
            (0xD4u << 24u),                               // scissor from 0,0
            (0xD5u << 24u) | 479u | (271u << 10u),        // to 479,271
            (0x12u << 24u) | (through ? 1u << 23u : 0u),  // vertex type
            0x0Cu << 24u,                                 // END
        };
        std::memcpy(memory_.raw_pointer(kList, sizeof words), words, sizeof words);
        ge_.run(kList, 0, {});
    }
    void quad(float x1, float y1, float x2, float y2, std::uint32_t color, std::uint32_t layer = DrawInfo::kNoLayer) {
        DrawInfo info;
        info.layer = layer;
        backend_.draw_started(info);
        backend_.triangle(ge_, vertex(x1, y1, color), vertex(x2, y1, color), vertex(x1, y2, color));
        backend_.triangle(ge_, vertex(x2, y1, color), vertex(x2, y2, color), vertex(x1, y2, color));
    }
    void sprite(float x1, float y1, float x2, float y2, std::uint32_t color, std::uint32_t layer) {
        DrawInfo info;
        info.layer = layer;
        info.through = true;
        backend_.draw_started(info);
        backend_.sprite(ge_, vertex(x1, y1, color), vertex(x2, y2, color));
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

int exercise(mhf::psp::vk::Context &context, mhf::psp::vk::Presenter &presenter) {
    using namespace mhf::psp;
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    OverlayImage overlay;
    LiveSettings live;
    live.wide_aspect = 2.0f; // the window's shape, as the frontend works it out with widescreen on
    auto backend = make_vulkan_backend(context, &presenter, 1, memory, TextureFilter::Auto, &overlay, &live);
    MHF_CHECK(backend != nullptr);
    if (!backend) return mhf::test::finish("widescreen Vulkan");
    Scene scene(memory, *backend);
    const float stretch = 2.0f / (480.0f / 272.0f);
    std::vector<std::uint32_t> window;
    std::uint32_t w = 0, h = 0;
    bool captured = true;
    // The list ends: the targets are read back into VRAM, to be checked before the flip (which later copies the picture
    // shown into VRAM too, at 480x272, for games that read it).
    const auto end_list = [&] { backend->flush(); };
    const auto flip = [&](bool capture) {
        if (capture) presenter.request_capture();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        if (capture && !presenter.take_capture(window, w, h)) captured = false;
    };
    const auto draw = [&] {
        scene.state(false);
        scene.quad(0, 0, 480, 272, kGreen); // 3D over the whole screen
        scene.state(true);
        scene.sprite(8, 8, 60, 56, kBlue, 3);       // the clock's corner, in a layer of its own
        scene.sprite(200, 100, 280, 140, kRed, 9);  // something in the middle
    };

    // The first flip makes the framebuffer a shown screen; the setting is taken at a flip.
    draw();
    end_list();
    flip(false);

    // Widescreen: the 2D over the 3D is narrowed by as much as the picture is stretched, toward the middle or, the
    // clock's corner, toward the left edge.
    draw();
    end_list();
    const float left = 240.0f - 40.0f / stretch, right = 240.0f + 40.0f / stretch, clock = 60.0f / stretch;
    MHF_CHECK(scene.vram(static_cast<std::uint32_t>(left) - 2u, 120) == kGreen);
    MHF_CHECK(scene.vram(static_cast<std::uint32_t>(left) + 2u, 120) == kRed);
    MHF_CHECK(scene.vram(static_cast<std::uint32_t>(right) - 2u, 120) == kRed);
    MHF_CHECK(scene.vram(static_cast<std::uint32_t>(right) + 2u, 120) == kGreen);
    MHF_CHECK(scene.vram(static_cast<std::uint32_t>(clock) - 2u, 30) == kBlue);
    MHF_CHECK(scene.vram(static_cast<std::uint32_t>(clock) + 2u, 30) == kGreen);
    MHF_CHECK(scene.vram(10, 30) == kBlue && scene.vram(30, 52) == kBlue && scene.vram(30, 58) == kGreen);
    flip(true);
    // ... and the picture fills the 2:1 window, no bars at its sides.
    if (captured && w == 1088u && h == 544u) {
        MHF_CHECK(window[272u * w + 2u] == kGreen && window[272u * w + w - 3u] == kGreen);
        MHF_CHECK(window[240u * w + 544u] == kRed); // the middle
    } else {
        std::printf("the swapchain cannot be read back here (%ux%u): the window was not checked\n", w, h);
    }

    // A screen without 3D (a menu): the picture keeps the PSP's shape, its edges' colour darker at its sides, and its 2D is
    // left alone. But for the first flip: 2D drawn before a flip's 3D follows the flip before, and so does the picture's
    // shape then, or that 2D would be too thin for one picture.
    const auto beside = [](std::uint32_t c) { return (c & 0x00FF00FFu) == 0 && ((c >> 8u) & 0xFFu) > 60u && ((c >> 8u) & 0xFFu) < 250u; };
    const auto menu = [&] {
        scene.state(true);
        scene.sprite(0, 0, 480, 272, kGreen, 2); // its background, over the whole screen
        scene.sprite(200, 100, 280, 140, kRed, 9);
    };
    menu();
    end_list();
    flip(true);
    if (captured && w == 1088u && h == 544u) {
        MHF_CHECK(window[272u * w + 2u] == kGreen && window[272u * w + w - 3u] == kGreen);
    }
    menu();
    end_list();
    MHF_CHECK(scene.vram(202, 120) == kRed && scene.vram(278, 120) == kRed && scene.vram(198, 120) == kGreen);
    flip(true);
    if (captured && w == 1088u && h == 544u) {
        MHF_CHECK(beside(window[272u * w + 2u]) && window[272u * w + 70u] == kGreen);
    }

    // Off: nothing is narrowed and the picture keeps the PSP's shape (from the flip after the setting changed).
    live.wide_aspect = 0.0f;
    draw();
    end_list();
    flip(false);
    draw();
    end_list();
    MHF_CHECK(scene.vram(202, 120) == kRed && scene.vram(198, 120) == kGreen && scene.vram(58, 30) == kBlue);
    flip(true);
    if (captured && w == 1088u && h == 544u) {
        MHF_CHECK(beside(window[272u * w + 2u]) && window[272u * w + 70u] == kGreen);
    }

    // HUD size: the clock's layer shrinks into the top left corner (half its size, 8,8-60,56 to 4,4-30,28), what else
    // is drawn keeps its size; with widescreen on it is narrowed after that.
    live.hud_size = 50;
    draw();
    end_list();
    MHF_CHECK(scene.vram(5, 5) == kBlue && scene.vram(28, 26) == kBlue && scene.vram(32, 20) == kGreen);
    MHF_CHECK(scene.vram(20, 30) == kGreen && scene.vram(202, 120) == kRed);
    flip(false);
    live.wide_aspect = 2.0f;
    draw();
    end_list();
    flip(false);
    draw();
    end_list();
    MHF_CHECK(scene.vram(static_cast<std::uint32_t>(30.0f / stretch) - 2u, 20) == kBlue);
    MHF_CHECK(scene.vram(static_cast<std::uint32_t>(30.0f / stretch) + 2u, 20) == kGreen && scene.vram(20, 30) == kGreen);
    flip(false);
    backend.reset();

    // Split screen: a player's view of its own (a ViewTarget, 360x135: 8:3), the shape its renderer is given, with frame
    // interpolation at 60 fps. Every picture of it fills the view, those in between the flips too.
    auto view = vk::ViewTarget::create(context, 360, 135);
    MHF_CHECK(view != nullptr);
    if (!view) return mhf::test::finish("widescreen Vulkan");
    LiveSettings player;
    player.wide_aspect = 360.0f / 135.0f;
    auto split = make_vulkan_backend(context, view.get(), 1, memory, TextureFilter::Auto, &overlay, &player, 60);
    MHF_CHECK(split != nullptr);
    if (!split) return mhf::test::finish("widescreen Vulkan");
    Scene in_view(memory, *split);
    std::uint64_t flips = 0;
    for (int i = 0; i < 8; ++i) {
        in_view.state(false);
        in_view.quad(0, 0, 480, 272, kGreen);
        in_view.state(true);
        in_view.sprite(200.0f + static_cast<float>(i), 100, 280.0f + static_cast<float>(i), 140, kRed, 9);
        split->flush();
        split->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        ++flips;
        while (split->next_wakeup()) split->tick(); // the pictures in between, then the flip's own
    }
    std::vector<std::uint32_t> picture;
    std::uint32_t pw = 0, ph = 0;
    MHF_CHECK(view->read(picture, pw, ph) && pw == 360u && ph == 135u);
    if (pw == 360u && ph == 135u) {
        MHF_CHECK(picture[67u * pw + 1u] == kGreen && picture[67u * pw + pw - 2u] == kGreen); // no bars at its sides
    }
    std::printf("split view: %llu pictures for %llu flips\n", static_cast<unsigned long long>(view->serial()),
                static_cast<unsigned long long>(flips));
    MHF_CHECK(view->serial() > flips); // pictures in between were shown
    split.reset();
    return mhf::test::finish("widescreen Vulkan");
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
    options.title = "test_widescreen_vk";
    options.hidden = true;
    options.width = 544; // a window of 2:1
    options.height = 272;
    options.scale = 2;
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
    auto presenter = mhf::psp::vk::Presenter::create(*context, [&host](int &w, int &h) { host.window_pixel_size(w, h); });
    if (!presenter) {
        std::printf("no swapchain: skipped\n");
        return kSkipCode;
    }
    return exercise(*context, *presenter);
}
