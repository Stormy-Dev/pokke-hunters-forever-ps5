// SPDX-License-Identifier: GPL-3.0-or-later
// Does HDR10 reach the display? Without Vulkan: four 3840x2160 framebuffers of 10 bits a channel (BT.2020, PQ) are
// registered and shown one after the other: red, green, blue (5 s each, 203 nits), then for 30 s four white fields of
// 100, 203, 400 and 1000 nits from left to right. The title's param.json declares HDR (attribute 0x20000000): the console
// takes the output's range from it as the title starts. Logged every 5 s: the flips, and what the output says it sends.
// What proves HDR: the output status' second word is 2 and the TV says so; that the buffers register does not.
#include "title_log.hpp"

#include <ps5platform/kernel.h>
#include <ps5platform/videoout.h>

#include <immintrin.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>

extern "C" void ps5_crash_set_step(const char *step);
extern "C" int sceVideoOutGetOutputStatus(std::int32_t handle, void *status);
extern "C" int sceVideoOutGetDeviceCapabilityInfo_(std::int32_t handle, void *info, std::uint64_t size);

using mhf::ps5::tlog;
using Clock = std::chrono::steady_clock;

namespace {

constexpr std::uint64_t kHdr10 = 0x8100070422000000; // 10:10:10:2, red in the low bits, BT.2020, PQ
constexpr int kPictures = 4;
constexpr int kTile = 128, kAcross = 30, kDown = 17; // 64 KiB tiles: each is one colour, so its inner order is no matter
constexpr std::size_t kTileBytes = std::size_t{64} << 10, kAlign = std::size_t{2} << 20;
constexpr std::size_t kBytes = (kTileBytes * kAcross * kDown + kAlign - 1) / kAlign * kAlign;

std::uint32_t pq(double nits) { // SMPTE ST 2084, ten bits
    const double y = std::pow(nits / 10000.0, 2610.0 / 16384.0);
    return static_cast<std::uint32_t>(std::lround(1023.0 * std::pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y), 2523.0 / 32.0)));
}
std::uint32_t colour(double r, double g, double b) { return 3u << 30 | pq(b) << 20 | pq(g) << 10 | pq(r); }

std::uint32_t at(int picture, int x, int y) {
    constexpr double kWhite = 203.0;
    if (picture == 0) return colour(kWhite, 0, 0);
    if (picture == 1) return colour(0, kWhite, 0);
    if (picture == 2) return colour(0, 0, kWhite);
    constexpr double nits[] = {100, 203, 400, 1000};
    const int field = (x - 1) / 7;
    if (x < 1 || field > 3 || (x - 1) % 7 == 6 || y < 4 || y > 12) return colour(0, 0, 0);
    return colour(nits[field], nits[field], nits[field]);
}

void log_output(std::int32_t handle, const char *when) {
    std::uint32_t s[64]{};
    const int r = sceVideoOutGetOutputStatus(handle, s);
    tlog("output %s: 0x%08x, words %x %x %x %x %x %x %x %x %x %x %x %x -> %s", when, static_cast<unsigned>(r), s[0], s[1], s[2], s[3], s[4],
         s[5], s[6], s[7], s[8], s[9], s[10], s[11], r != 0 ? "unknown" : s[1] == 2 ? "HDR" : s[1] == 1 ? "SDR" : "neither SDR nor HDR");
}

bool show() {
    ps5_crash_set_step("open");
    const std::int32_t out = sceVideoOutOpen(PS5_VIDEO_OUT_USER_SYSTEM, 0, 0, nullptr);
    if (out < 0) return tlog("FAIL open 0x%08x", static_cast<unsigned>(out)), false;
    std::uint64_t able[8]{};
    const int asked = sceVideoOutGetDeviceCapabilityInfo_(out, able, sizeof able[0]);
    tlog("display's abilities: 0x%08x, %llx (0x80: HDR %s)", static_cast<unsigned>(asked), static_cast<unsigned long long>(able[0]), able[0] & 0x80 ? "yes" : "no");
    log_output(out, "at open");
    const int fast = sceVideoOutIsOutputSupported(out, PS5_VIDEO_OUT_MODE_HIGH_FRAME_RATE, nullptr, nullptr, nullptr);
    const int set = fast > 0 ? sceVideoOutConfigureOutput(out, PS5_VIDEO_OUT_MODE_HIGH_FRAME_RATE, nullptr, nullptr, nullptr) : -1;
    tlog("119.88 Hz: supported %d, set 0x%08x", fast, static_cast<unsigned>(set));

    ps5_crash_set_step("buffers");
    std::int64_t physical = -1;
    void *address = nullptr;
    int r = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), kBytes * kPictures, kAlign, PS5_KERNEL_DIRECT_TYPE_CPU, &physical);
    if (r == 0)
        r = sceKernelMapDirectMemory(&address, kBytes * kPictures,
                                     PS5_KERNEL_PROT_CPU_READ | PS5_KERNEL_PROT_CPU_WRITE | PS5_KERNEL_PROT_GPU_READ | PS5_KERNEL_PROT_GPU_WRITE, 0,
                                     physical, kAlign);
    if (r != 0) return tlog("FAIL memory 0x%08x", static_cast<unsigned>(r)), false;
    auto *memory = static_cast<std::uint8_t *>(address);
    ps5_video_out_buffer buffers[kPictures]{};
    for (int p = 0; p < kPictures; ++p) {
        buffers[p].data = memory + kBytes * p;
        auto *pixel = reinterpret_cast<std::uint32_t *>(memory + kBytes * p);
        for (int y = 0; y < kDown; ++y)
            for (int x = 0; x < kAcross; ++x) {
                const std::uint32_t c = at(p, x, y);
                for (int i = 0; i < kTile * kTile; ++i) *pixel++ = c;
            }
    }
    for (std::size_t i = 0; i < kBytes * kPictures; i += 64) _mm_clflush(memory + i); // the display reads memory, not the cache
    _mm_mfence();
    sceVideoOutSetFlipRate(out, 0);
    alignas(16) std::uint8_t attribute[PS5_VIDEO_OUT_ATTRIBUTE_BYTES]{};
    sceVideoOutSetBufferAttribute2(attribute, kHdr10, PS5_VIDEO_OUT_TILING_64KB_R_X, 3840, 2160, 0, 0, 0);
    r = sceVideoOutRegisterBuffers2(out, 0, 0, buffers, kPictures, attribute, 0, nullptr);
    tlog("%s registering HDR10 buffers: 0x%08x (0x80290003: the title does not count as HDR)", r == 0 ? "PASS" : "FAIL", static_cast<unsigned>(r));
    if (r != 0) return false;

    ps5_crash_set_step("show");
    const auto start = Clock::now();
    long flips = 0, failed = 0;
    int last = -1;
    double told = 0.0;
    for (double t = 0.0; t < 45.0; t = std::chrono::duration<double>(Clock::now() - start).count()) {
        const int picture = t < 15.0 ? static_cast<int>(t / 5.0) : 3;
        if (picture != last) tlog("%.1f s: %s", t, picture == 0 ? "red" : picture == 1 ? "green" : picture == 2 ? "blue" : "fields 100, 203, 400, 1000 nits");
        last = picture;
        if (sceVideoOutSubmitFlip(out, picture, PS5_VIDEO_OUT_FLIP_VSYNC, ++flips) != 0) ++failed;
        while (sceVideoOutIsFlipPending(out) > 0) sceVideoOutWaitVblank(out);
        if (t - told >= 5.0) {
            tlog("%.1f s: %ld flips, %ld refused", t, flips, failed);
            log_output(out, "now");
            told = t;
        }
    }
    log_output(out, "at the end");
    sceVideoOutClose(out);
    return true;
}

} // namespace

extern "C" int mhf_title_main(const char *, const char *) {
    mhf::ps5::title_log_init(MHF_LOG_HOST);
    tlog("MHForever-PS5 HDR probe, build %s", MHF_BUILD_ID);
    const bool ok = show();
    tlog("==== HDR probe done: %s", ok ? "shown" : "not shown");
    mhf::ps5::title_log_flush();
    return 0;
}
