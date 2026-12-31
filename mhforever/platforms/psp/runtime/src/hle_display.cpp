// sceDisplay and sceCtrl. The host reads DisplayState and feeds ControllerState (mhf/psp/host.hpp).

#include "flip_trace.hpp"
#include "hle.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include "kernel.hpp"

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

#include "mhf/psp/host.hpp"


namespace mhf::psp {

namespace {
struct VideoState {
    DisplayState display;
    ControllerState controller;
    bool stick_presses_dpad{true}; // set_stick_presses_dpad
    std::uint32_t sampling_cycle{};
    std::uint32_t sampling_mode{};
    int display_mode{};
    int width{480};
    int height{272};
    std::uint32_t previous_buttons{}; // sceCtrlReadLatch
};
VideoState &video(Runtime &rt) { return rt.state<VideoState>(); }

std::uint64_t vcount(Runtime &rt) { return rt.kernel().vblank_count(); }
std::uint64_t next_vblank(Runtime &rt) { return rt.kernel().vblank_start_us(vcount(rt) + 1); }
// Microseconds since the current vblank period began, and the period's length.
std::uint64_t vblank_phase(Runtime &rt) {
    const std::uint64_t now = rt.kernel().now_us(), start = rt.kernel().vblank_start_us(vcount(rt));
    return now > start ? now - start : 0;
}
} // namespace

const DisplayState &display_state(Runtime &rt) { return video(rt).display; }
void set_controller_state(Runtime &rt, const ControllerState &state) { video(rt).controller = state; }
const ControllerState &controller_state(Runtime &rt) { return video(rt).controller; }
void set_stick_presses_dpad(Runtime &rt, bool on) { video(rt).stick_presses_dpad = on; }

namespace hle {
namespace {

void DisplaySetMode(Runtime &rt, Context &ctx) {
    auto &v = video(rt);
    v.display_mode = sarg(ctx, 0);
    v.width = sarg(ctx, 1);
    v.height = sarg(ctx, 2);
    ret(ctx, 0);
}

void DisplayGetMode(Runtime &rt, Context &ctx) {
    const auto &v = video(rt);
    if (arg(ctx, 0) != 0) rt.memory().store32(arg(ctx, 0), static_cast<std::uint32_t>(v.display_mode));
    if (arg(ctx, 1) != 0) rt.memory().store32(arg(ctx, 1), static_cast<std::uint32_t>(v.width));
    if (arg(ctx, 2) != 0) rt.memory().store32(arg(ctx, 2), static_cast<std::uint32_t>(v.height));
    ret(ctx, 0);
}

void DisplaySetFrameBuf(Runtime &rt, Context &ctx) {
    auto &d = video(rt).display;
    auto &p = perf(rt);
    ++p.frames;
    gpu::FlipTrace::get().flip();
    const std::uint64_t now = rt.now_us();
    {
        // A frame of more than 100 ms (the game runs at 30 or 60): the game's thread computed for `cpu` of it (loading,
        // decompressing, code run by the interpreter) or waited (files, a lock, the host).
        const std::uint64_t cpu = host_thread_cpu_us();
        const std::string &tag = rt.options().log_tag;
        const Kernel::LongWait w = rt.kernel().take_longest_wait();
        if (p.late) p.late->flip(tag, now, cpu, Kernel::wait_name(w.type), w.object, w.us, rt.kernel().take_waited());
        if (p.last_frame != 0 && now - p.last_frame > 100'000u) {
            // The busiest system calls in it (a game polling something in a loop).
            Runtime::HotCalls &calls = rt.hot_calls();
            std::string busiest;
            for (int n = 0; n < 4; ++n) {
                std::size_t best = Runtime::HotCalls::kSize;
                for (std::size_t i = 0; i < Runtime::HotCalls::kSize; ++i) {
                    if (calls.name[i] != nullptr && calls.count[i] != 0 &&
                        (best == Runtime::HotCalls::kSize || calls.count[i] > calls.count[best]))
                        best = i;
                }
                if (best == Runtime::HotCalls::kSize) break;
                busiest += (busiest.empty() ? "" : ", ") + std::string(calls.name[best]) + " " + std::to_string(calls.count[best]);
                calls.count[best] = 0;
            }
            std::fprintf(stderr, "[hitch]%s%s frame of %.0f ms: game thread computed %.0f ms of it; longest wait %.0f ms, "
                                 "thread '%s' on %s '%s'; calls: %s\n",
                         tag.empty() ? "" : " ", tag.c_str(), static_cast<double>(now - p.last_frame) / 1000.0,
                         static_cast<double>(cpu - p.last_frame_cpu) / 1000.0, static_cast<double>(w.us) / 1000.0,
                         w.thread.c_str(), Kernel::wait_name(w.type), w.object.c_str(), busiest.c_str());
        }
        rt.hot_calls().clear();
        p.last_frame = now;
        p.last_frame_cpu = cpu;
    }
    if (p.last_report == 0) p.last_report = now;
    if (now - p.last_report >= 5'000'000u) {
        const double seconds = static_cast<double>(now - p.last_report) / 1e6;
        const std::uint64_t ge_us = p.ge_us.exchange(0, std::memory_order_relaxed);
        // CPU time of the game's thread (every guest thread is a fiber on it) and of the drawing thread, as a share of one
        // core: whichever is near 100 % is what limits the speed.
        const std::uint64_t game_cpu = host_thread_cpu_us(), ge_cpu = p.ge_thread_cpu_us.load(std::memory_order_relaxed);
        std::fprintf(stderr, "[perf] cpu: game thread %.0f%%, drawing thread %.0f%% of one core\n",
                     100.0 * static_cast<double>(game_cpu - p.last_game_cpu) / (seconds * 1e6),
                     100.0 * static_cast<double>(ge_cpu - p.last_ge_cpu) / (seconds * 1e6));
        p.last_game_cpu = game_cpu;
        p.last_ge_cpu = ge_cpu;
        const std::uint64_t transform = p.transform_us.load(std::memory_order_relaxed);
        const std::uint64_t assemble = p.assemble_us.load(std::memory_order_relaxed);
        const double per_frame = p.frames ? 1000.0 * static_cast<double>(p.frames) : 1.0;
        if (transform != p.last_transform || assemble != p.last_assemble) { // MHF_GE_TIMES=1
            std::fprintf(stderr, "[perf] display lists per frame: vertices %.1f ms, primitives and drawing %.1f ms\n",
                     static_cast<double>(transform - p.last_transform) / per_frame * 1000.0 / 1000.0,
                     static_cast<double>(assemble - p.last_assemble) / per_frame * 1000.0 / 1000.0);
            double n[5];
            for (int i = 0; i < 5; ++i) {
                const std::uint64_t now_at = p.drawn[i].load(std::memory_order_relaxed);
                n[i] = static_cast<double>(now_at - p.last_drawn[i]) / (p.frames ? static_cast<double>(p.frames) : 1.0);
                p.last_drawn[i] = now_at;
            }
            std::fprintf(stderr, "[perf] drawn per frame: %.0f commands in %.0f groups, %.0f vertices read, %.0f made, %.0f 3D triangles\n",
                         n[0], n[1], n[2], n[3], n[4]);
        }
        p.last_transform = transform;
        p.last_assemble = assemble;
        std::fprintf(stderr, "[perf] %.1f fps, display lists %.0f%% of the time (%.1f ms per frame)\n",
                     static_cast<double>(p.frames) / seconds, 100.0 * static_cast<double>(ge_us) / (seconds * 1e6),
                     p.frames ? static_cast<double>(ge_us) / 1000.0 / static_cast<double>(p.frames) : 0.0);
        p.frames = 0;
        p.last_report = now;
    }
    p.game_thread_cpu_us.store(host_thread_cpu_us(), std::memory_order_relaxed);
    d.framebuffer = arg(ctx, 0);
    if (arg(ctx, 1) != 0) d.stride = arg(ctx, 1);
    d.pixel_format = arg(ctx, 2);
    ++d.frames;
    rt.note_frame();
    rt.run_frame_hook();
    ge_present(rt, d.framebuffer, d.stride, d.pixel_format);
    ret(ctx, 0);
}

void DisplayGetFrameBuf(Runtime &rt, Context &ctx) {
    const auto &d = video(rt).display;
    if (arg(ctx, 0) != 0) rt.memory().store32(arg(ctx, 0), d.framebuffer);
    if (arg(ctx, 1) != 0) rt.memory().store32(arg(ctx, 1), d.stride);
    if (arg(ctx, 2) != 0) rt.memory().store32(arg(ctx, 2), d.pixel_format);
    ret(ctx, 0);
}

void DisplayWaitVblankStart(Runtime &rt, Context &ctx) {
    gpu::FlipTrace::get().mark("g:vblank?");
    rt.kernel().wait(Kernel::WaitType::Vblank, 0, next_vblank(rt));
    gpu::FlipTrace::get().mark("g:vblank!");
    ret(ctx, 0);
}

void DisplayGetVcount(Runtime &rt, Context &ctx) { ret(ctx, static_cast<std::uint32_t>(vcount(rt))); }

void DisplayIsVblank(Runtime &rt, Context &ctx) {
    // The visible part lasts 272 of 286 lines.
    const std::uint64_t period = rt.kernel().vblank_period_us();
    ret(ctx, vblank_phase(rt) >= period * 272 / 286 ? 1u : 0u);
}

void DisplayGetCurrentHcount(Runtime &rt, Context &ctx) {
    const std::uint64_t period = rt.kernel().vblank_period_us();
    ret(ctx, static_cast<std::uint32_t>(std::min<std::uint64_t>(vblank_phase(rt) * 286 / period, 285)));
}

void DisplayGetAccumulatedHcount(Runtime &rt, Context &ctx) {
    ret(ctx, static_cast<std::uint32_t>(vcount(rt) * 286 + vblank_phase(rt) * 286 / rt.kernel().vblank_period_us()));
}

void DisplayGetFramePerSec(Runtime &, Context &ctx) {
    ret(ctx, std::bit_cast<std::uint32_t>(59.9400599f));
    ctx.fpr[0] = 59.9400599f;
}

void DisplayZero(Runtime &, Context &ctx) { ret(ctx, 0); }
void DisplayIsForeground(Runtime &, Context &ctx) { ret(ctx, 1); }

// The buttons the game sees. With a second stick of its own (RuntimeOptions::second_stick), or while a host hook reads the
// host's right stick itself, that stick does not press the d-pad too.
std::uint32_t pad_buttons(Runtime &rt) {
    const VideoState &state = video(rt);
    const auto &c = state.controller;
    if (!rt.options().second_stick && state.stick_presses_dpad) return c.buttons;
    return (c.buttons & ~(buttons::kUp | buttons::kDown | buttons::kLeft | buttons::kRight)) | c.dpad_buttons;
}

// A direction of the second stick as the game reads it: 0 to 255, centred at 128.
std::uint8_t stick_byte(float v) { return static_cast<std::uint8_t>(std::clamp(std::lround(128.0f + v * 127.5f), 0l, 255l)); }

// SceCtrlData: u32 timestamp, u32 buttons, u8 lx, u8 ly, u8 reserved[6]. A PSP remaster on the PS3 finds the second
// stick in the first two reserved bytes (x, y), and mods written for one look there too (a free camera): centred is 128,
// so the zeros of a PSP would push it all the time.
void write_samples(Runtime &rt, std::uint32_t address, int count, bool negative) {
    const auto &c = video(rt).controller;
    gpu::FlipTrace::get().mark("g:pad");
    const std::uint32_t held = pad_buttons(rt);
    const auto stamp = static_cast<std::uint32_t>(rt.kernel().now_us());
    auto &mem = rt.memory();
    for (int i = 0; i < count; ++i) {
        const std::uint32_t at = address + static_cast<std::uint32_t>(i) * 16u;
        mem.store32(at, stamp);
        mem.store32(at + 4, negative ? ~held : held);
        mem.store8(at + 8, c.lx);
        mem.store8(at + 9, c.ly);
        for (std::uint32_t r = 10; r < 16; ++r) mem.store8(at + r, 0);
        if (rt.options().second_stick || rt.code_mods() != nullptr) {
            // The game's own second stick would move again what a host hook moves with it.
            const bool taken = rt.options().second_stick && !video(rt).stick_presses_dpad;
            mem.store8(at + 10, stick_byte(taken ? 0.0f : c.right_stick_x));
            mem.store8(at + 11, stick_byte(taken ? 0.0f : c.right_stick_y));
        }
    }
}

void CtrlSetSamplingCycle(Runtime &rt, Context &ctx) {
    ret(ctx, video(rt).sampling_cycle);
    video(rt).sampling_cycle = arg(ctx, 0);
}

void CtrlGetSamplingCycle(Runtime &rt, Context &ctx) {
    rt.memory().store32(arg(ctx, 0), video(rt).sampling_cycle);
    ret(ctx, 0);
}

void CtrlSetSamplingMode(Runtime &rt, Context &ctx) {
    ret(ctx, video(rt).sampling_mode);
    video(rt).sampling_mode = arg(ctx, 0);
}

void CtrlGetSamplingMode(Runtime &rt, Context &ctx) {
    rt.memory().store32(arg(ctx, 0), video(rt).sampling_mode);
    ret(ctx, 0);
}

int sample_count(Context &ctx) {
    const int n = sarg(ctx, 1);
    return n < 1 ? 1 : (n > 64 ? 64 : n);
}

void CtrlPeekBufferPositive(Runtime &rt, Context &ctx) {
    write_samples(rt, arg(ctx, 0), sample_count(ctx), false);
    ret(ctx, static_cast<std::uint32_t>(sample_count(ctx)));
}

void CtrlPeekBufferNegative(Runtime &rt, Context &ctx) {
    write_samples(rt, arg(ctx, 0), sample_count(ctx), true);
    ret(ctx, static_cast<std::uint32_t>(sample_count(ctx)));
}

// Read variants block until the next sample, which the PSP takes once per frame by default.
void CtrlReadBufferPositive(Runtime &rt, Context &ctx) {
    const std::uint32_t address = arg(ctx, 0);
    const int count = sample_count(ctx);
    rt.kernel().wait(Kernel::WaitType::Vblank, 0, next_vblank(rt));
    write_samples(rt, address, count, false);
    ret(ctx, static_cast<std::uint32_t>(count));
}

void CtrlReadBufferNegative(Runtime &rt, Context &ctx) {
    const std::uint32_t address = arg(ctx, 0);
    const int count = sample_count(ctx);
    rt.kernel().wait(Kernel::WaitType::Vblank, 0, next_vblank(rt));
    write_samples(rt, address, count, true);
    ret(ctx, static_cast<std::uint32_t>(count));
}

// Latch: {u32 make, u32 break, u32 press, u32 release}. We report the current press state only.
void CtrlLatch(Runtime &rt, Context &ctx) {
    auto &v = video(rt);
    const std::uint32_t now = pad_buttons(rt);
    const std::uint32_t address = arg(ctx, 0);
    rt.memory().store32(address + 0, now & ~v.previous_buttons);
    rt.memory().store32(address + 4, v.previous_buttons & ~now);
    rt.memory().store32(address + 8, now);
    rt.memory().store32(address + 12, ~now);
    v.previous_buttons = now;
    ret(ctx, 1);
}

void CtrlZero(Runtime &, Context &ctx) { ret(ctx, 0); }

const HleFunction kFunctions[] = {
    {"sceDisplay", 0x0E20F177u, "sceDisplaySetMode", &DisplaySetMode},
    {"sceDisplay", 0xDEA197D4u, "sceDisplayGetMode", &DisplayGetMode},
    {"sceDisplay", 0x289D82FEu, "sceDisplaySetFrameBuf", &DisplaySetFrameBuf},
    {"sceDisplay", 0xEEDA2E54u, "sceDisplayGetFrameBuf", &DisplayGetFrameBuf},
    {"sceDisplay", 0x984C27E7u, "sceDisplayWaitVblankStart", &DisplayWaitVblankStart},
    {"sceDisplay", 0x46F186C3u, "sceDisplayWaitVblankStartCB", &DisplayWaitVblankStart},
    {"sceDisplay", 0x36CDFADEu, "sceDisplayWaitVblank", &DisplayWaitVblankStart},
    {"sceDisplay", 0x8EB9EC49u, "sceDisplayWaitVblankCB", &DisplayWaitVblankStart},
    {"sceDisplay", 0x9C6EAAD7u, "sceDisplayGetVcount", &DisplayGetVcount},
    {"sceDisplay", 0x4D4E10ECu, "sceDisplayIsVblank", &DisplayIsVblank},
    {"sceDisplay", 0x773DD3A3u, "sceDisplayGetCurrentHcount", &DisplayGetCurrentHcount},
    {"sceDisplay", 0x210EAB3Au, "sceDisplayGetAccumulatedHcount", &DisplayGetAccumulatedHcount},
    {"sceDisplay", 0xDBA6C4C4u, "sceDisplayGetFramePerSec", &DisplayGetFramePerSec},
    {"sceDisplay", 0x7ED59BC4u, "sceDisplaySetHoldMode", &DisplayZero},
    {"sceDisplay", 0xA544C486u, "sceDisplaySetResumeMode", &DisplayZero},
    {"sceDisplay", 0xB4F378FAu, "sceDisplayIsForeground", &DisplayIsForeground},
    {"sceCtrl", 0x6A2774F3u, "sceCtrlSetSamplingCycle", &CtrlSetSamplingCycle},
    {"sceCtrl", 0x02BAAD91u, "sceCtrlGetSamplingCycle", &CtrlGetSamplingCycle},
    {"sceCtrl", 0x1F4011E6u, "sceCtrlSetSamplingMode", &CtrlSetSamplingMode},
    {"sceCtrl", 0xDA6B76A1u, "sceCtrlGetSamplingMode", &CtrlGetSamplingMode},
    {"sceCtrl", 0x3A622550u, "sceCtrlPeekBufferPositive", &CtrlPeekBufferPositive},
    {"sceCtrl", 0xC152080Au, "sceCtrlPeekBufferNegative", &CtrlPeekBufferNegative},
    {"sceCtrl", 0x1F803938u, "sceCtrlReadBufferPositive", &CtrlReadBufferPositive},
    {"sceCtrl", 0x60B81F86u, "sceCtrlReadBufferNegative", &CtrlReadBufferNegative},
    {"sceCtrl", 0x0B588501u, "sceCtrlReadLatch", &CtrlLatch},
    {"sceCtrl", 0xB1D0E5CDu, "sceCtrlPeekLatch", &CtrlLatch},
    {"sceCtrl", 0xA7144800u, "sceCtrlSetIdleCancelThreshold", &CtrlZero},
    {"sceCtrl", 0x687660FAu, "sceCtrlGetIdleCancelThreshold", &CtrlZero},
};

} // namespace

std::span<const HleFunction> display_functions() { return kFunctions; }

Perf &perf(Runtime &rt) { return rt.state<Perf>(); }

} // namespace hle

std::uint64_t host_thread_cpu_us() {
#if defined(_WIN32)
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
    const auto to_100ns = [](const FILETIME &f) {
        return (static_cast<std::uint64_t>(f.dwHighDateTime) << 32u) | f.dwLowDateTime;
    };
    return (to_100ns(kernel) + to_100ns(user)) / 10u;
#else
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0;
    return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000u + static_cast<std::uint64_t>(ts.tv_nsec) / 1000u;
#endif
}

std::uint64_t game_thread_cpu_us(Runtime &rt) { return hle::perf(rt).game_thread_cpu_us.load(std::memory_order_relaxed); }

} // namespace mhf::psp
