// The hunting horn's songs over the quest HUD as both GPU renderers show them: built as test_horn_songs_gl (OpenGL) and
// test_horn_songs_vk (Vulkan, issue #216), the same checks. The renderer tells, flip by flip, whether it drew the quest
// HUD (LiveSettings::quest_hud, from the clock in its corner); the session then puts the songs' card in the overlay
// (session.cpp, show_songs), which the renderer draws over every picture it shows, the in-between pictures of frame
// interpolation too, at the overlay's shape (widescreen: the stretched picture's). A stand-in for the session does what
// it does with them here: the card up while the HUD is found and the songs are on, down otherwise. Made-up draws and a
// made-up card in a window of 2:1 with widescreen on and 60 fps; no game data. The window is read back from MHF_GL_DUMP's
// pictures (OpenGL) or from a split-screen player's view (Vulkan, vk::ViewTarget). Runs off screen in CI (SDL's offscreen
// video driver, Mesa's llvmpipe and lavapipe); exits with code 77 (CTest SKIP_RETURN_CODE) only when there is no OpenGL
// 3.3 or no Vulkan.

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

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr int kSkipCode = 77;
#if defined(MHF_TEST_OPENGL)
constexpr const char *kSuite = "horn songs OpenGL";
#else
constexpr const char *kSuite = "horn songs Vulkan";
#endif
constexpr std::uint32_t kList = 0x08100000u; // a display list that only sets the state, in user memory
constexpr std::uint32_t kGreen = 0xFF00FF00u, kRed = 0xFF0000FFu, kBlue = 0xFFFF0000u, kYellow = 0xFF00FFFFu;
constexpr int kWidth = 544, kHeight = 272; // the window: 2:1
constexpr float kAspect = 2.0f;
// The card in the overlay, at the window's pixels (the overlay has the window's shape): by the left edge, under the HUD.
constexpr int kCardX1 = 10, kCardY1 = 100, kCardX2 = 90, kCardY2 = 140;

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
            0x9Cu << 24u,                                // framebuffer at VRAM 0
            (0x9Du << 24u) | 512u,                       // a row of 512
            (0xD2u << 24u) | 3u,                         // 8888
            (0xD4u << 24u),                              // scissor from 0,0
            (0xD5u << 24u) | 479u | (271u << 10u),       // to 479,271
            (0x12u << 24u) | (through ? 1u << 23u : 0u), // vertex type
            0x0Cu << 24u,                                // END
        };
        std::memcpy(memory_.raw_pointer(kList, sizeof words), words, sizeof words);
        ge_.run(kList, 0, {});
    }
    void quad(float x1, float y1, float x2, float y2, std::uint32_t color) {
        DrawInfo info;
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

private:
    psprecomp::GuestMemory &memory_;
    mhf::psp::gpu::Ge ge_;
    mhf::psp::gpu::Backend &backend_;
};

// A picture shown in the window, RGBA8 (R in the low byte), from the top left.
struct Picture {
    std::vector<std::uint32_t> pixels;
    int width = 0, height = 0;
    [[nodiscard]] std::uint32_t at(int x, int y) const { return pixels[static_cast<std::size_t>(y) * width + x] | 0xFF000000u; }
};

// The window as the test sees it: `shown` after every present() and tick(), `take` the pictures shown since the last take.
struct Window {
    std::function<void()> shown;
    std::function<std::vector<Picture>()> take;
};

using MakeBackend = std::function<std::unique_ptr<mhf::psp::gpu::Backend>(psprecomp::GuestMemory &, mhf::psp::LiveSettings &,
                                                                          mhf::psp::OverlayImage &)>;

int exercise(const MakeBackend &make_backend, const Window &window) {
    using namespace mhf::psp;
    psprecomp::GuestMemory memory(32u * 1024u * 1024u);
    LiveSettings live;
    live.wide_aspect = kAspect; // widescreen on, as the frontend works it out for the window
    OverlayImage overlay;
    auto backend = make_backend(memory, live, overlay);
    MHF_CHECK(backend != nullptr);
    if (!backend) return mhf::test::finish(kSuite);
    Scene scene(memory, *backend);

    // The session's part (show_songs and its worker): the card over the game while the renderer finds the quest HUD
    // and the songs are on, at the window's shape; taken down otherwise.
    bool songs_on = true;
    const auto session = [&] {
        const bool want = live.quest_hud.load() && songs_on;
        std::lock_guard lock(overlay.mutex);
        if (want == overlay.visible) return;
        overlay.visible = want;
        overlay.width = want ? kWidth : 0;
        overlay.height = want ? kHeight : 0;
        overlay.aspect = want ? kAspect : 0.0f;
        overlay.pixels.assign(static_cast<std::size_t>(kWidth) * kHeight, 0u); // see-through
        for (int y = kCardY1; y < kCardY2; ++y) {
            for (int x = kCardX1; x < kCardX2; ++x) overlay.pixels[static_cast<std::size_t>(y) * kWidth + x] = kYellow;
        }
        ++overlay.generation;
    };
    // A flip of a quest (3D over the whole screen, the clock in its corner, something moving in the middle) or, without
    // `hud`, of a menu over the 3D (no clock). Then the rest of the flip's time (a game at 30 fps): the in-between
    // pictures go out when they are due.
    int step = 0;
    const auto flip = [&](bool hud) {
        scene.state(false);
        scene.quad(0, 0, 480, 272, kGreen);
        scene.state(true);
        if (hud) scene.sprite(8, 8, 60, 56, kBlue, 3); // the clock's corner, in a layer of its own
        const float x = 200.0f + static_cast<float>(step++ % 8) * 4.0f;
        scene.sprite(x, 100, x + 80, 140, kRed, 9);
        backend->flush();
        backend->present(psprecomp::GuestMemory::kVramPhysicalBase, 512, 3);
        window.shown();
        session();
        const auto next_flip = std::chrono::steady_clock::now() + std::chrono::milliseconds(33);
        while (const auto due = backend->next_wakeup()) {
            std::this_thread::sleep_until(*due);
            backend->tick();
            window.shown();
        }
        std::this_thread::sleep_until(next_flip); // the card fades in by the clock
    };
    const auto card_shown = [](const Picture &p) {
        return p.at(kCardX1 + 2, kCardY1 + 2) == kYellow && p.at(40, 120) == kYellow && p.at(kCardX2 - 2, kCardY2 - 2) == kYellow;
    };
    // Flips with the card coming up, the pictures shown meanwhile left out: for `ms` at least (the card's 150 ms fade-in),
    // then until a picture shows it whole. A loaded machine shows fewer pictures in that time, and the fade may still be
    // under way after it (up to 3 s; the checks after it then fail).
    const auto flips_for = [&](bool hud, int ms) {
        const auto start = std::chrono::steady_clock::now();
        const auto until = start + std::chrono::milliseconds(ms), latest = start + std::chrono::seconds(3);
        bool whole = false;
        while (std::chrono::steady_clock::now() < until || (!whole && std::chrono::steady_clock::now() < latest)) {
            flip(hud);
            const std::vector<Picture> shown = window.take();
            if (!shown.empty()) whole = card_shown(shown.back());
        }
    };
    const auto card_gone = [](const Picture &p) { return p.at(kCardX1 + 2, kCardY1 + 2) != kYellow && p.at(40, 120) != kYellow; };

    // The first flip makes the framebuffer a shown screen; from the next the clock is found as the quest HUD.
    flip(true);
    flip(true);
    MHF_CHECK(live.quest_hud.load());
    flips_for(true, 250);

    // The card over every picture, the in-between ones too: in place at the window's left edge (the overlay at the
    // window's shape, not letterboxed to the PSP's), never gone for a picture, the game's stretched 3D right next to it.
    for (int i = 0; i < 6; ++i) flip(true);
    std::vector<Picture> pictures = window.take();
    std::printf("%zu pictures for 6 flips with the songs up\n", pictures.size());
    MHF_CHECK(pictures.size() > 6); // in-between pictures were shown
    bool all = !pictures.empty(), sized = true;
    for (const Picture &p : pictures) {
        sized = sized && p.width == kWidth && p.height == kHeight;
        if (!sized) break;
        all = all && card_shown(p) && p.at(kCardX2 + 4, 120) == kGreen && p.at(2, 60) == kGreen && p.at(kWidth - 3, 120) == kGreen;
    }
    MHF_CHECK(sized);
    MHF_CHECK(all);

    // No quest HUD (a menu over the game): the card goes, and comes back with the HUD.
    flip(false);
    MHF_CHECK(!live.quest_hud.load());
    flip(false);
    flip(false);
    pictures = window.take();
    MHF_CHECK(sized && !pictures.empty() && card_gone(pictures.back()));
    flips_for(true, 250);
    flip(true);
    pictures = window.take();
    MHF_CHECK(sized && !pictures.empty() && card_shown(pictures.back()));

    // Switched off (the Game tab) with the HUD up: no card; on again, the card.
    songs_on = false;
    flip(true);
    flip(true);
    pictures = window.take();
    MHF_CHECK(live.quest_hud.load());
    MHF_CHECK(sized && !pictures.empty() && card_gone(pictures.back()));
    songs_on = true;
    flips_for(true, 250);
    flip(true);
    pictures = window.take();
    MHF_CHECK(sized && !pictures.empty() && card_shown(pictures.back()));
    backend.reset();
    return mhf::test::finish(kSuite);
}

} // namespace

#if defined(MHF_TEST_OPENGL)

// The window's pictures written by MHF_GL_DUMP (every picture shown, bottom row last), read in the order shown.
std::vector<Picture> read_dumps(const fs::path &folder) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto &entry : fs::directory_iterator(folder, ec)) files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    std::vector<Picture> out;
    for (const fs::path &file : files) {
        std::ifstream in(file, std::ios::binary);
        std::string magic;
        int w = 0, h = 0, most = 0;
        in >> magic >> w >> h >> most;
        in.get();
        if (magic != "P6" || w <= 0 || h <= 0) continue;
        std::vector<unsigned char> rgb(static_cast<std::size_t>(w) * h * 3u);
        in.read(reinterpret_cast<char *>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
        Picture p;
        p.width = w;
        p.height = h;
        p.pixels.resize(static_cast<std::size_t>(w) * h);
        for (std::size_t i = 0; i < p.pixels.size(); ++i) {
            p.pixels[i] = rgb[i * 3u] | (static_cast<std::uint32_t>(rgb[i * 3u + 1u]) << 8u) |
                          (static_cast<std::uint32_t>(rgb[i * 3u + 2u]) << 16u);
        }
        out.push_back(std::move(p));
        in.close();
        fs::remove(file, ec);
    }
    return out;
}

int main() {
    std::error_code ec;
    const fs::path dumps =
        fs::temp_directory_path(ec) / ("mhf_test_horn_songs_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dumps, ec);
    const std::string folder = dumps.string();
#if defined(_WIN32)
    _putenv_s("MHF_GL_DUMP", folder.c_str());
    _putenv_s("MHF_GL_DUMP_EVERY", "1");
#else
    setenv("MHF_GL_DUMP", folder.c_str(), 1);
    setenv("MHF_GL_DUMP_EVERY", "1", 1);
#endif
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("SDL video unavailable: %s\n", SDL_GetError());
        fs::remove_all(dumps, ec);
        return kSkipCode;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window *sdl_window = SDL_CreateWindow("test_horn_songs_gl", kWidth, kHeight, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (sdl_window == nullptr) {
        std::printf("OpenGL window unavailable: %s\n", SDL_GetError());
        SDL_Quit();
        fs::remove_all(dumps, ec);
        return kSkipCode;
    }
    bool started = true;
    Window window;
    window.shown = [] {};
    window.take = [&dumps] { return read_dumps(dumps); };
    const int result = exercise([&](psprecomp::GuestMemory &memory, mhf::psp::LiveSettings &live, mhf::psp::OverlayImage &overlay) {
        auto backend = mhf::psp::make_gl_backend(sdl_window, 1, memory, mhf::psp::TextureFilter::Auto, &overlay, 60, &live);
        started = backend != nullptr;
        return backend;
    }, window);
    fs::remove_all(dumps, ec);
    SDL_DestroyWindow(sdl_window);
    SDL_Quit();
    if (!started) {
        std::printf("no OpenGL 3.3: skipped\n");
        return kSkipCode;
    }
    return result;
}

#else

int main() {
#if defined(_WIN32)
    _putenv_s("MHF_VK_DUMP_EVEN", "1"); // every in-between picture, however busy the machine
#else
    setenv("MHF_VK_DUMP_EVEN", "1", 1); // every in-between picture, however busy the machine
#endif
    mhf::host::SdlHost host;
    mhf::host::HostOptions options;
    options.title = "test_horn_songs_vk";
    options.hidden = true;
    options.vulkan = true;
    mhf::host::VulkanWindow vulkan;
    if (!host.open(options) || !host.vulkan_window(vulkan)) {
        std::printf("no Vulkan loader: skipped\n");
        return kSkipCode;
    }
    mhf::psp::vk::WindowHooks hooks; // no surface: the pictures go to a player's view
    hooks.get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vulkan.get_instance_proc_addr);
    auto context = mhf::psp::vk::Context::create(hooks);
    if (!context) {
        std::printf("no Vulkan 1.1 device: skipped\n");
        return kSkipCode;
    }
    auto view = mhf::psp::vk::ViewTarget::create(*context, kWidth, kHeight);
    MHF_CHECK(view != nullptr);
    if (!view) return mhf::test::finish(kSuite);
    // Every picture published, read back as it comes (the latest; the test waits for the GPU each time).
    std::vector<Picture> pictures;
    std::uint64_t serial = 0;
    Window window;
    window.shown = [&] {
        if (view->serial() == serial) return;
        serial = view->serial();
        Picture p;
        std::uint32_t w = 0, h = 0;
        if (!view->read(p.pixels, w, h)) return;
        p.width = static_cast<int>(w);
        p.height = static_cast<int>(h);
        pictures.push_back(std::move(p));
    };
    window.take = [&] { return std::exchange(pictures, {}); };
    const int result = exercise([&](psprecomp::GuestMemory &memory, mhf::psp::LiveSettings &live, mhf::psp::OverlayImage &overlay) {
        return mhf::psp::make_vulkan_backend(*context, view.get(), 1, memory, mhf::psp::TextureFilter::Auto, &overlay, &live, 60);
    }, window);
    view.reset();
    return result;
}

#endif
