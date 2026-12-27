// Runner for split screen's pictures (Vulkan only): a recompiled homebrew program run once alone through the Vulkan
// renderer into the window (vk::Presenter), then <n> times at once, each runtime with a renderer of its own on one
// shared vk::Context drawing into a picture of its own (vk::ViewTarget), put together by the compositor.
//
// usage: <runner> <program.elf> --memstick <dir> [--instances <n>] [--shows-picture]
// --shows-picture: the program's last picture must not be all black (motiontest shows moving shapes).
//
// Checks that every runtime at once writes what the lone run wrote, that each one's last picture is exactly one of the
// lone run's last two pictures in the window (same size, same presentation pass; the program's last flip races its
// exit, so a run may end on the picture before), and that the compositor puts each exactly in its part of the picture
// (no border, each part as large as a view: drawn 1:1). Then once more with a border, where the views are drawn a
// little smaller: the border's pixels are checked exactly, the pictures within a tolerance (see scaled_difference).
// Prints "split: ..." at the end. Exits with 77 (CTest SKIP_RETURN_CODE) when there is no Vulkan.

#include "mhf/psp/generated.hpp"
#include "mhf/psp/host.hpp"
#include "mhf/psp/runtime.hpp"

#include "host/sdl_host.hpp"
#include "vk_backend.hpp"
#include "vk_compositor.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef MHF_PROGRAM
#error "MHF_PROGRAM must name the recompiled program"
#endif
#define MHF_CONCAT2(a, b) a##b
#define MHF_CONCAT(a, b) MHF_CONCAT2(a, b)
#define MHF_STRINGIFY2(a) #a
#define MHF_STRINGIFY(a) MHF_STRINGIFY2(a)

namespace mhf::psp::generated {
const Program &MHF_CONCAT(MHF_PROGRAM, _program)();
}

namespace {

namespace vk = mhf::psp::vk;

constexpr int kSkipCode = 77;
constexpr int kScale = 2; // the window is 960x544: the renderer's internal resolution is the same

// The window, every picture it shows also copied out (waiting for the GPU each time) and kept when it differs from the
// one before.
class CapturingTarget final : public vk::PictureTarget {
public:
    explicit CapturingTarget(vk::Presenter &p) : p_(p) {}
    std::vector<std::vector<std::uint32_t>> pictures;
    std::uint32_t width = 0, height = 0;
    [[nodiscard]] VkDescriptorSetLayout set_layout() const override { return p_.set_layout(); }
    [[nodiscard]] VkSampler sampler(bool linear) const override { return p_.sampler(linear); }
    [[nodiscard]] VkExtent2D extent() const override { return p_.extent(); }
    bool acquire(VkSemaphore acquired, std::uint32_t &index) override {
        p_.request_capture();
        return p_.acquire(acquired, index);
    }
    void record(VkCommandBuffer cmd, std::uint32_t index, const Layer *layers, std::size_t count) override {
        p_.record(cmd, index, layers, count);
    }
    [[nodiscard]] VkSemaphore rendered(std::uint32_t index) const override { return p_.rendered(index); }
    bool present(std::uint32_t index) override {
        const bool ok = p_.present(index);
        std::vector<std::uint32_t> picture;
        if (p_.take_capture(picture, width, height) && (pictures.empty() || pictures.back() != picture)) {
            pictures.push_back(std::move(picture));
        }
        return ok;
    }

private:
    vk::Presenter &p_;
};

struct Run {
    int code = -1;
    std::string out;   // what the program wrote to stdout
    std::string error; // a runtime that could not run it
    std::uint64_t pictures = 0;
};

Run run_one(const char *elf, const std::filesystem::path &memstick, vk::Context &context, vk::PictureTarget &target) {
    Run result;
    std::mutex mutex;
    std::error_code ec;
    std::filesystem::remove_all(memstick, ec);
    std::filesystem::create_directories(memstick, ec);
    mhf::psp::RuntimeOptions options;
    options.memstick_root = memstick;
    options.console = [&](int fd, std::string_view text) {
        if (fd != 1) {
            std::fwrite(text.data(), 1, text.size(), stderr);
            return;
        }
        std::lock_guard lock(mutex);
        result.out.append(text);
    };
    try {
        mhf::psp::Runtime runtime{options};
        runtime.load_elf(elf);
        mhf::psp::Runtime *rt = &runtime;
        mhf::psp::set_gpu_backend_factory(runtime, [&context, &target, rt]() {
            return mhf::psp::make_vulkan_backend(context, &target, kScale, rt->memory());
        });
        const auto &program = mhf::psp::generated::MHF_CONCAT(MHF_PROGRAM, _program)();
        result.code = runtime.run(program, std::string("ms0:/PSP/GAME/") + MHF_STRINGIFY(MHF_PROGRAM) + "/EBOOT.PBP");
        mhf::psp::stop_gpu_backend(runtime); // the renderer is gone (its frames waited for) before the picture is read
    } catch (const std::exception &e) {
        result.error = e.what();
    }
    return result;
}

// Pixels of `got` (got_w wide) in `rect` that differ from `want` (want_w x want_h, the rect's size).
int exact_difference(const std::vector<std::uint32_t> &got, std::uint32_t got_w, const mhf::psp::ViewRect &rect,
                     const std::vector<std::uint32_t> &want, const char *what) {
    int wrong = 0;
    for (int y = 0; y < rect.height; ++y) {
        for (int x = 0; x < rect.width; ++x) {
            const std::uint32_t g = got[static_cast<std::size_t>(rect.y + y) * got_w + static_cast<std::size_t>(rect.x + x)] | 0xFF000000u;
            const std::uint32_t w = want[static_cast<std::size_t>(y) * static_cast<std::size_t>(rect.width) + static_cast<std::size_t>(x)] |
                                    0xFF000000u;
            if (g != w && ++wrong <= 3) std::fprintf(stderr, "%s: pixel %d,%d is %08x, expected %08x\n", what, x, y, g, w);
        }
    }
    return wrong;
}

// A view drawn into a smaller `rect` is resampled (linear filtering, 960x544 into a few pixels less): compared with the
// reference at the nearest pixel, the mean difference per channel stays small where the picture is smooth and grows only
// at sharp edges. Returns that mean (0..255).
double scaled_difference(const std::vector<std::uint32_t> &got, std::uint32_t got_w, const mhf::psp::ViewRect &rect,
                         const std::vector<std::uint32_t> &want, std::uint32_t want_w, std::uint32_t want_h) {
    double sum = 0.0;
    for (int y = 0; y < rect.height; ++y) {
        for (int x = 0; x < rect.width; ++x) {
            const std::uint32_t g = got[static_cast<std::size_t>(rect.y + y) * got_w + static_cast<std::size_t>(rect.x + x)];
            const auto wx = static_cast<std::uint32_t>((static_cast<double>(x) + 0.5) * want_w / rect.width);
            const auto wy = static_cast<std::uint32_t>((static_cast<double>(y) + 0.5) * want_h / rect.height);
            const std::uint32_t w = want[static_cast<std::size_t>(wy) * want_w + wx];
            for (int c = 0; c < 3; ++c) sum += std::abs(static_cast<int>((g >> (8 * c)) & 0xFFu) - static_cast<int>((w >> (8 * c)) & 0xFFu));
        }
    }
    return sum / (3.0 * rect.width * rect.height);
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <program.elf> --memstick <dir> [--instances <n>] [--shows-picture]\n", argv[0]);
        return 2;
    }
    std::filesystem::path root = "memstick-split";
    int instances = 4;
    bool shows_picture = false;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--memstick") == 0 && i + 1 < argc) {
            root = argv[++i];
        } else if (std::strcmp(argv[i], "--instances") == 0 && i + 1 < argc) {
            instances = std::clamp(std::atoi(argv[++i]), 1, 4);
        } else if (std::strcmp(argv[i], "--shows-picture") == 0) {
            shows_picture = true;
        } else {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }

    mhf::host::SdlHost host;
    mhf::host::HostOptions host_options;
    host_options.title = "split";
    host_options.hidden = true;
    host_options.scale = kScale;
    host_options.vulkan = true;
    mhf::host::VulkanWindow window;
    if (!host.open(host_options) || !host.vulkan_window(window)) {
        std::printf("no Vulkan loader: skipped\n");
        return kSkipCode;
    }
    vk::WindowHooks hooks;
    hooks.get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(window.get_instance_proc_addr);
    hooks.instance_extensions = window.instance_extensions;
    hooks.create_surface = [create = window.create_surface](VkInstance instance, VkSurfaceKHR &surface) {
        return create(instance, &surface);
    };
    auto context = vk::Context::create(hooks);
    std::unique_ptr<vk::Presenter> presenter;
    if (context) presenter = vk::Presenter::create(*context, [&host](int &w, int &h) { host.window_pixel_size(w, h); });
    if (!presenter) {
        std::printf("no Vulkan device that can show pictures in the window: skipped\n");
        return kSkipCode;
    }

    // ---- alone, into the window
    std::vector<std::vector<std::uint32_t>> lone_pictures;
    std::uint32_t ref_w = 0, ref_h = 0;
    Run alone;
    // Twice, the second counts: the first makes the pipelines, and while it does the drawing falls behind, so that a program
    // that ends soon (the GE test) ends before its last pictures were shown.
    for (int turn = 0; turn < 2; ++turn) {
        CapturingTarget target(*presenter);
        alone = run_one(argv[1], root / "alone", *context, target);
        lone_pictures = std::move(target.pictures);
        ref_w = target.width;
        ref_h = target.height;
    }
    std::fwrite(alone.out.data(), 1, alone.out.size(), stdout);
    if (!alone.error.empty()) {
        std::fprintf(stderr, "error: %s\n", alone.error.c_str());
        return 1;
    }
    if (lone_pictures.empty()) {
        std::printf("the swapchain cannot be read back here: skipped\n");
        return kSkipCode;
    }
    const std::vector<std::uint32_t> &reference = lone_pictures.back();
    // A black picture would prove little: a program that shows something must have.
    std::size_t lit = 0;
    for (const std::uint32_t p : reference) lit += (p & 0x00FFFFFFu) != 0 ? 1u : 0u;
    std::printf("split: the lone run showed %zu different pictures, the last %ux%u with %zu pixels not black\n",
                lone_pictures.size(), ref_w, ref_h, lit);
    if (shows_picture && lit == 0) {
        std::printf("split: check(s) failed: the lone run showed nothing\n");
        return 1;
    }

    // ---- <n> at once, each into a picture of its own, the compositor running all along
    int failures = 0;
    std::vector<std::unique_ptr<vk::ViewTarget>> views;
    std::vector<vk::ViewTarget *> view_pointers;
    for (int k = 0; k < instances; ++k) {
        views.push_back(vk::ViewTarget::create(*context, ref_w, ref_h));
        if (!views.back()) return 1;
        view_pointers.push_back(views.back().get());
    }
    // The compositor's picture: each view's part exactly a view's size.
    const std::uint32_t out_w = instances >= 3 ? 2 * ref_w : ref_w;
    const std::uint32_t out_h = instances >= 2 ? 2 * ref_h : ref_h;
    auto output = vk::ViewTarget::create(*context, out_w, out_h);
    vk::Compositor::Options exact;
    exact.border = 0;
    auto compositor = output ? vk::Compositor::create(*context, *output, view_pointers, exact) : nullptr;
    if (!compositor) return 1;
    compositor->start();
    std::vector<Run> runs(static_cast<std::size_t>(instances));
    std::vector<std::vector<std::uint32_t>> view_pictures(static_cast<std::size_t>(instances));
    std::vector<std::thread> threads;
    const auto started = std::chrono::steady_clock::now();
    for (int k = 0; k < instances; ++k) {
        threads.emplace_back([&, k] {
            runs[static_cast<std::size_t>(k)] =
                run_one(argv[1], root / ("instance" + std::to_string(k)), *context, *views[static_cast<std::size_t>(k)]);
        });
    }
    for (std::thread &t : threads) t.join();
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    compositor->stop();
    std::printf("split: %d runtimes in %.2f s, %llu pictures composed meanwhile\n", instances, seconds,
                static_cast<unsigned long long>(compositor->pictures()));

    for (int k = 0; k < instances; ++k) {
        const Run &r = runs[static_cast<std::size_t>(k)];
        if (!r.error.empty() || r.code != alone.code || r.out != alone.out) {
            ++failures;
            std::fprintf(stderr, "runtime %d: exit code %d (alone: %d)%s%s\n--- its output:\n%s---\n", k + 1, r.code, alone.code,
                         r.error.empty() ? "" : ", error: ", r.error.c_str(), r.out.c_str());
        }
        std::vector<std::uint32_t> &picture = view_pictures[static_cast<std::size_t>(k)];
        std::uint32_t w = 0, h = 0;
        if (!views[static_cast<std::size_t>(k)]->read(picture, w, h) || w != ref_w || h != ref_h) {
            ++failures;
            std::fprintf(stderr, "runtime %d: no picture\n", k + 1);
            continue;
        }
        const std::size_t last = lone_pictures.size() - 1;
        const bool matches = picture == lone_pictures[last] || (last > 0 && picture == lone_pictures[last - 1]);
        std::printf("split: runtime %d's last picture is the lone run's %s\n", k + 1,
                    picture == lone_pictures[last] ? "last" : matches ? "last but one" : "-- none of its last two");
        if (!matches) {
            ++failures;
            const std::string what = "runtime " + std::to_string(k + 1) + "'s picture";
            const int wrong = exact_difference(picture, w, {0, 0, static_cast<int>(w), static_cast<int>(h)}, reference, what.c_str());
            std::fprintf(stderr, "%s: %d pixels differ from the lone run's last picture in the window\n", what.c_str(), wrong);
            // An older picture of the lone run (the run ended early) is another fault than one the lone run never showed.
            const auto older = std::find(lone_pictures.begin(), lone_pictures.end(), picture);
            if (older == lone_pictures.end()) std::fprintf(stderr, "%s: the lone run never showed it\n", what.c_str());
            else std::fprintf(stderr, "%s: it is the lone run's picture %td of %zu\n", what.c_str(), older - lone_pictures.begin() + 1, lone_pictures.size());
        }
    }

    // ---- the last pictures put together: each part exactly its view's picture
    std::vector<std::uint32_t> whole;
    std::uint32_t whole_w = 0, whole_h = 0;
    if (!compositor->compose() || !output->read(whole, whole_w, whole_h)) {
        ++failures;
        std::fprintf(stderr, "the compositor made no picture\n");
    } else {
        for (int k = 0; k < instances; ++k) {
            const mhf::psp::ViewRect rect =
                vk::Compositor::view_rect(instances, k, static_cast<int>(whole_w), static_cast<int>(whole_h), exact);
            const std::string what = "part " + std::to_string(k + 1) + " of the composed picture";
            if (const int wrong = exact_difference(whole, whole_w, rect, view_pictures[static_cast<std::size_t>(k)], what.c_str())) {
                ++failures;
                std::fprintf(stderr, "%s: %d pixels differ\n", what.c_str(), wrong);
            }
        }
    }
    compositor.reset();

    // ---- once more with a border (several players only)
    if (instances > 1) {
        vk::Compositor::Options bordered;
        bordered.border = 2;
        for (int c = 0; c < 3; ++c) bordered.border_color[c] = 0.25f; // grey: told apart from a black picture
        auto with_border = vk::Compositor::create(*context, *output, view_pointers, bordered);
        if (!with_border || !with_border->compose() || !output->read(whole, whole_w, whole_h)) {
            ++failures;
            std::fprintf(stderr, "the compositor made no picture with a border\n");
        } else {
            const std::vector<mhf::psp::ViewRect> rects =
                mhf::psp::split_layout(instances, static_cast<int>(whole_w), static_cast<int>(whole_h));
            const std::uint32_t border_pixel = 0xFF404040u; // 0.25 in UNORM8
            for (int k = 0; k < instances; ++k) {
                const mhf::psp::ViewRect &rect = rects[static_cast<std::size_t>(k)];
                int wrong = 0;
                for (int y = rect.y; y < rect.y + rect.height; ++y) {
                    for (int x = rect.x; x < rect.x + rect.width; ++x) {
                        const bool edge = x < rect.x + 2 || x >= rect.x + rect.width - 2 || y < rect.y + 2 || y >= rect.y + rect.height - 2;
                        if (edge && whole[static_cast<std::size_t>(y) * whole_w + static_cast<std::size_t>(x)] != border_pixel) ++wrong;
                    }
                }
                const mhf::psp::ViewRect inner = vk::Compositor::view_rect(instances, k, static_cast<int>(whole_w),
                                                                            static_cast<int>(whole_h), bordered);
                const double mean = scaled_difference(whole, whole_w, inner, view_pictures[static_cast<std::size_t>(k)], ref_w, ref_h);
                std::printf("split: part %d with a border: %d border pixels wrong, mean difference %.2f of 255\n", k + 1, wrong, mean);
                if (wrong != 0 || mean > 4.0) ++failures;
            }
        }
    }

    // Shutting down in order: the renderers are gone, the compositors stopped; the pictures, then the window.
    output.reset();
    views.clear();
    presenter.reset();
    context.reset();
    if (failures != 0) {
        std::printf("split: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("split: %d runtimes at once on one Vulkan device, each picture as one alone, composed exactly\n", instances);
    return 0;
}
