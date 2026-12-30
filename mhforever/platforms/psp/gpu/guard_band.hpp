#pragma once

// The GE's 4096x4096 space of screen coordinates: a triangle with a corner outside it is not drawn at all (ge.cpp,
// Ge::draw_triangle). One rule for everything that places 3D triangles: the GE (one vertex at a time and side by side) and
// both renderers' in-between pictures. In a picture wider than the PSP's the space is larger.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace mhf::psp::gpu {

struct GuardBand {
    float low = 0.0f, high = 4096.0f; // in x and in y, the screen offset included
    [[nodiscard]] bool holds(float x, float y) const { return x >= low && x < high && y >= low && y < high; }
    bool operator==(const GuardBand &) const = default;
};

// The space `times` as wide and as high about its middle.
[[nodiscard]] constexpr GuardBand wider_band(float times) { return {2048.0f - 2048.0f * times, 2048.0f + 2048.0f * times}; }

// The space for a picture `stretch` times as wide as the PSP's (HudLayout::stretch, 1: its own shape, and the PSP's space).
// A wide picture is drawn from nearer the eye (mhfu's wide_place.hpp), and the nearer a corner, the further out it lands:
// a wall beside the camera lost a whole triangle for a picture or two, and one saw through it (2026-12-27). The nearer
// plane alone needs 1.5 times at 32:9; sixteen keeps long pieces close to the camera whole too (a palm's trunk): on the
// PS5 it left out 80 to 95 % fewer triangles that belong in the picture than four times did, at the same frame rate. MHF_GUARD_BAND=<times>: another size, 1 the PSP's as before.
// `any_shape`: in the PSP's shape too. A monster's landing throws up clouds of sixteen sheets each, bigger than the screen; with the camera
// among them their corners left the PSP's space one after the other, and the dust flickered (Freedom Unite's Teostra, 2026-12-30).
[[nodiscard]] inline GuardBand guard_band_for(float stretch, bool any_shape = false) {
    static const float times = [] {
        const char *v = std::getenv("MHF_GUARD_BAND");
        const float asked = v != nullptr ? static_cast<float>(std::atof(v)) : 16.0f;
        return asked >= 1.0f ? std::min(asked, 16.0f) : 16.0f;
    }();
    return any_shape || stretch > 1.01f ? wider_band(times) : GuardBand{}; // 16:9 is the PSP's shape but for a pixel or two (near_for)
}

// How much of the picture a triangle would cover, in PSP pixels, cut cleanly at the near plane and at the picture's edges:
// its corners in clip space (x, y, z, w).
[[nodiscard]] inline float area_in_picture(const std::array<std::array<float, 4>, 3> &corners) {
    using Point = std::array<float, 4>;
    std::array<Point, 9> shape{}, cut{}; // a corner more at most for each of the five planes
    std::size_t n = 3;
    std::copy(corners.begin(), corners.end(), shape.begin());
    const auto inside = [](const Point &p, int plane) {
        switch (plane) {
        case 0: return p[2] + p[3];
        case 1: return p[3] + p[0];
        case 2: return p[3] - p[0];
        case 3: return p[3] + p[1];
        default: return p[3] - p[1];
        }
    };
    for (int plane = 0; plane < 5; ++plane) {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const Point &p = shape[i], &q = shape[(i + 1) % n];
            const float dp = inside(p, plane), dq = inside(q, plane);
            if (dp > 0.0f) cut[kept++] = p;
            if ((dp > 0.0f) != (dq > 0.0f)) {
                const float s = dp / (dp - dq);
                for (std::size_t k = 0; k < 4; ++k) cut[kept][k] = p[k] + (q[k] - p[k]) * s;
                ++kept;
            }
        }
        shape = cut;
        n = kept;
        if (n < 3) return 0.0f;
    }
    float twice = 0.0f;
    for (std::size_t i = 0; i < n; ++i) {
        const Point &p = shape[i], &q = shape[(i + 1) % n];
        if (!(p[3] > 0.0f) || !(q[3] > 0.0f)) return 0.0f;
        twice += p[0] / p[3] * (q[1] / q[3]) - q[0] / q[3] * (p[1] / p[3]);
    }
    return std::abs(twice) * 0.5f * 240.0f * 136.0f;
}

// MHF_GUARD_BAND_LOG=1: counts the triangles left out for a corner outside the space although a part of them (over a PSP
// pixel) belongs in the picture: holes, unless something nearer covers the place or the game does not draw that side. One
// line a second when there were any. Asked only for triangles already left out, so without the log it costs nothing.
class LeftOut {
public:
    explicit LeftOut(const char *where) : where_(where) {}
    [[nodiscard]] static bool on() {
        static const bool on = std::getenv("MHF_GUARD_BAND_LOG") != nullptr;
        return on;
    }
    // Any thread.
    void add(const std::array<std::array<float, 4>, 3> &corners) {
        const float area = area_in_picture(corners);
        if (!(area > 1.0f)) return;
        seen_.fetch_add(1, std::memory_order_relaxed);
        auto largest = largest_.load(std::memory_order_relaxed);
        const auto size = static_cast<std::uint32_t>(area);
        while (size > largest && !largest_.compare_exchange_weak(largest, size, std::memory_order_relaxed)) {}
    }
    // After each picture (or display list), on one thread.
    void picture_done() {
        ++pictures_;
        if (const std::uint32_t seen = seen_.exchange(0, std::memory_order_relaxed); seen != 0) {
            ++with_any_;
            triangles_ += seen;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - since_ < std::chrono::seconds(1)) return;
        if (with_any_ != 0) {
            std::fprintf(stderr, "[guard band] %s: %u of %u pictures miss %llu triangles, the largest %u pixels\n", where_, with_any_, pictures_,
                         static_cast<unsigned long long>(triangles_), largest_.load(std::memory_order_relaxed));
        }
        since_ = now;
        pictures_ = with_any_ = 0;
        triangles_ = 0;
        largest_.store(0, std::memory_order_relaxed);
    }

private:
    const char *where_;
    std::atomic<std::uint32_t> seen_{0}, largest_{0};
    std::uint32_t pictures_{}, with_any_{};
    std::uint64_t triangles_{};
    std::chrono::steady_clock::time_point since_{std::chrono::steady_clock::now()};
};

} // namespace mhf::psp::gpu
