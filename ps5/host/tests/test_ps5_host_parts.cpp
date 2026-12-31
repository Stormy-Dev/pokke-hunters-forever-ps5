// SPDX-License-Identifier: GPL-3.0-or-later
// The PS5 host's console-independent parts on the PC: the pad mapping, the audio queue and the Vulkan presenter (on an
// offscreen target, lavapipe). Run: test_ps5_host_parts [--no-vulkan]
#include "audio_queue.hpp"
#include "frame_pump.hpp"
#include "pad_map.hpp"
#include "pad_seats.hpp"
#include "vk_presenter.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char *);

namespace {
int failures = 0;
#define EXPECT(cond)                                                                                                   \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

using namespace mhf::ps5;

void test_pad() {
    PadSample s;
    s.connected = true;
    mhf::host::PadBindings b;
    auto g = map_pad(s, b);
    EXPECT(!g.south && !g.guide && g.left_x == 0.0f && g.left_y == 0.0f);

    s.buttons = pad_bits::kCross | pad_bits::kCircle | pad_bits::kOptions | pad_bits::kUp;
    g = map_pad(s, b);
    EXPECT(g.south && g.east && g.start && g.up && !g.west && !g.north && !g.down);

    // Triggers count for the shoulders by default (left_shoulder+left_trigger), by bit or by travel.
    s.buttons = 0;
    s.left_trigger = 200;
    g = map_pad(s, b);
    EXPECT(g.left_shoulder && !g.right_shoulder);
    s.left_trigger = 20;
    g = map_pad(s, b);
    EXPECT(!g.left_shoulder);
    s.buttons = pad_bits::kR2;
    EXPECT(map_pad(s, b).right_shoulder);

    // Touchpad halves: right = guide (menu), left = back (Select).
    s.buttons = pad_bits::kTouchpad;
    s.touch_count = 1;
    s.touch_x = 1500;
    g = map_pad(s, b);
    EXPECT(g.guide && !g.select);
    s.touch_x = 300;
    g = map_pad(s, b);
    EXPECT(!g.guide && g.select);

    // Sticks: dead zone, full range, the right stick as the PSP's when chosen.
    s = {};
    s.connected = true;
    s.left_x = 255;
    s.left_y = 0;
    s.right_x = 135; // inside the dead zone
    g = map_pad(s, b);
    EXPECT(std::fabs(g.left_x - 1.0f) < 0.01f && std::fabs(g.left_y + 1.0f) < 0.02f && g.right_x == 0.0f);
    b.stick = "right";
    s.right_x = 0;
    g = map_pad(s, b);
    EXPECT(g.left_x < -0.99f);
    b.stick = "";
    EXPECT(map_pad(s, b).left_x == 0.0f);

    // Custom bindings: several sources, unbound, unknown.
    b = {};
    b.south = "west + north";
    b.east = "";
    b.west = "nonsense";
    s.buttons = pad_bits::kTriangle | pad_bits::kCircle | pad_bits::kSquare;
    g = map_pad(s, b);
    EXPECT(g.south && !g.east && !g.west);

    // The system overlay and a lost pad give an idle pad.
    s.buttons = pad_bits::kCross | pad_bits::kIntercepted;
    EXPECT(!map_pad(s, {}).south);
    s.buttons = pad_bits::kCross;
    s.connected = false;
    EXPECT(!map_pad(s, {}).south);
}

// Rebinding: only buttons that went down count, the right touchpad half (guide) never does, a trigger past its point does.
void test_newly_pressed() {
    PadSample before, now;
    before.connected = now.connected = true;
    before.buttons = pad_bits::kCross; // held since the row was picked
    now.buttons = pad_bits::kCross | pad_bits::kUp;
    auto n = newly_pressed(before, now);
    EXPECT(n.size() == 1 && n[0] == "dpad_up");
    EXPECT(newly_pressed(now, now).empty());
    now = {};
    now.connected = true;
    now.buttons = pad_bits::kTouchpad;
    now.touch_count = 1;
    now.touch_x = 1500; // right half: the guide button
    EXPECT(newly_pressed(before, now).empty());
    now.touch_x = 300; // left half: Select
    n = newly_pressed({}, now);
    EXPECT(n.size() == 1 && n[0] == "back");
    now = {};
    now.connected = true;
    now.left_trigger = 200;
    n = newly_pressed({}, now);
    EXPECT(n.size() == 1 && n[0] == "left_trigger");
}

void test_audio() {
    // 44100 → 48000: a full second in gives ~48000 frames out, a sine keeps its frequency and level.
    AudioQueue q(44100, 48000, 44100 * 2);
    std::vector<std::int16_t> in(44100 * 2);
    for (int i = 0; i < 44100; ++i) {
        const auto v = static_cast<std::int16_t>(std::lround(10000.0 * std::sin(2.0 * M_PI * 1000.0 * i / 44100.0)));
        in[static_cast<std::size_t>(i) * 2] = v;
        in[static_cast<std::size_t>(i) * 2 + 1] = static_cast<std::int16_t>(-v);
    }
    EXPECT(q.push(in.data(), 44100) == 44100);
    std::vector<std::int16_t> out(47000 * 2);
    q.pull(out.data(), 47000);
    EXPECT(q.stats().starved == 0);
    // Zero crossings of the left channel: 1000 Hz → about 2 per ms.
    int crossings = 0;
    double peak = 0;
    for (std::size_t i = 1; i < 47000; ++i) {
        if ((out[i * 2 - 2] < 0) != (out[i * 2] < 0)) ++crossings;
        peak = std::max(peak, std::fabs(static_cast<double>(out[i * 2])));
        EXPECT(out[i * 2 + 1] == -out[i * 2] || std::abs(out[i * 2 + 1] + out[i * 2]) <= 1);
    }
    const double ms = 47000.0 / 48.0;
    EXPECT(std::fabs(crossings / ms - 2.0) < 0.01);
    EXPECT(peak > 9900 && peak <= 10000);
    // ~44100 * 47000/48000 consumed.
    EXPECT(std::abs(static_cast<long>(q.queued()) - (44100 - 43181)) <= 2);

    // Starving gives silence, counted; overfilling drops, counted.
    AudioQueue small(48000, 48000, 100);
    std::vector<std::int16_t> some(200 * 2, 1000);
    EXPECT(small.push(some.data(), 200) == 100);
    EXPECT(small.stats().dropped == 100);
    std::vector<std::int16_t> o(150 * 2, 7);
    small.pull(o.data(), 150);
    EXPECT(o[0] == 1000 && o[299] == 0 && small.stats().starved > 0);

    // Speed: twice as fast consumes twice as much.
    AudioQueue fast(48000, 48000, 1000);
    std::vector<std::int16_t> k(1000 * 2, 0);
    fast.push(k.data(), 1000);
    fast.set_speed(2.0f);
    std::vector<std::int16_t> o2(200 * 2);
    fast.pull(o2.data(), 200);
    EXPECT(fast.queued() == 600);
}

void test_fit() {
    Rect r = fit_rect(480, 272, 1920, 1080);
    EXPECT(r.h == 1080 && r.w == 1905 && r.x == 7 && r.y == 0);
    r = fit_rect(480, 272, 3840, 2160);
    EXPECT(r.h == 2160 && r.w == 3811);
    r = fit_rect(480, 272, 960, 1000);
    EXPECT(r.w == 960 && r.h == 544 && r.y == 228);
    r = fit_rect(0, 272, 960, 1000);
    EXPECT(r.w == 0);
}

void test_modes() {
    // The console's TV in the T2 run: 4K at 119.88 and 59.94 Hz only -> 4K at 59.94.
    EXPECT(choose_mode({{3840, 2160, 119880}, {3840, 2160, 59940}}, 1920, 1080) == 1);
    // RUFFLE5's run: 4K, 1440p, 1080p at 59.94 -> 1080p.
    EXPECT(choose_mode({{3840, 2160, 59940}, {2560, 1440, 59940}, {1920, 1080, 59940}}, 1920, 1080) == 2);
    // 60.00 counts as 59.94 is not available; 50 Hz loses.
    EXPECT(choose_mode({{1920, 1080, 50000}, {3840, 2160, 60000}}, 1920, 1080) == 1);
    EXPECT(choose_mode({}, 1920, 1080) == -1);
    // The Vulkan renderer wants 119.88 Hz: taken when offered, else the nearest.
    EXPECT(choose_mode({{3840, 2160, 119880}, {3840, 2160, 59940}}, 3840, 2160, 119880) == 0);
    EXPECT(choose_mode({{3840, 2160, 59940}}, 3840, 2160, 119880) == 0);
    EXPECT(choose_mode({{3840, 2160, 59940}, {1920, 1080, 120000}}, 3840, 2160, 119880) == 1);
}

void test_pump() {
    // A slow display (5 ms a picture) and a fast producer: nothing blocks, the newest picture is shown last, and
    // submitted = shown + skipped.
    std::atomic<std::uint32_t> last{0};
    std::atomic<int> sizes_ok{1};
    FramePump pump([&](const std::uint32_t *p, int w, int h) {
        if (w != 4 || h != 2) sizes_ok = 0;
        last = p[w * h - 1];
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return true;
    });
    std::vector<std::uint32_t> frame(8 * 2); // stride 8, width 4
    const auto t0 = std::chrono::steady_clock::now();
    for (std::uint32_t i = 1; i <= 200; ++i) {
        for (auto &v : frame) v = i;
        pump.submit(frame.data(), 4, 2, 8);
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    EXPECT(ms < 100.0); // 200 submits never waited for the 5 ms display
    pump.drain();
    const auto st = pump.stats();
    EXPECT(st.submitted == 200 && st.shown + st.skipped == 200 && st.skipped > 100);
    EXPECT(last == 200u && sizes_ok == 1);
    // A display that fails stops the pump; later pictures are only counted.
    FramePump failing([](const std::uint32_t *, int, int) { return false; });
    failing.submit(frame.data(), 4, 2, 8);
    failing.drain();
    failing.submit(frame.data(), 4, 2, 8);
    EXPECT(failing.stats().stopped && failing.stats().shown == 1);
}

void test_presenter() {
    VkPresenter p;
    VkPresenter::Options o;
    o.display = false;
    o.target_w = 960;
    o.target_h = 600; // letterbox: 960x544 at y 28
    o.linear = false;
    std::vector<std::string> log;
    if (!p.open(vkGetInstanceProcAddr, o, [&](const std::string &l) { log.push_back(l); })) {
        for (auto &l : log) std::printf("%s\n", l.c_str());
        std::printf("FAIL presenter open\n");
        ++failures;
        return;
    }
    for (auto &l : log) std::printf("  %s\n", l.c_str());
    // A 480x272 picture in a 512-wide buffer: red left half, blue right half, a green row 0 (ABGR8888, R low byte).
    std::vector<std::uint32_t> frame(512 * 272, 0xFFFFFFFFu);
    for (int y = 0; y < 272; ++y)
        for (int x = 0; x < 480; ++x) frame[static_cast<std::size_t>(y) * 512 + x] = y == 0 ? 0xFF00FF00u : (x < 240 ? 0xFF0000FFu : 0xFFFF0000u);
    for (int i = 0; i < 5; ++i) EXPECT(p.present(frame.data(), 480, 272, 512));
    const auto px = p.read_target();
    EXPECT(px.size() == 960u * 600u);
    if (px.size() != 960u * 600u) return;
    auto at = [&](int x, int y) { return px[static_cast<std::size_t>(y) * 960 + x] & 0x00FFFFFFu; }; // 0xRRGGBB
    EXPECT(at(10, 5) == 0x000000);       // bar above
    EXPECT(at(10, 595) == 0x000000);     // bar below
    EXPECT(at(10, 28) == 0x00FF00);      // the green first row
    EXPECT(at(10, 100) == 0xFF0000);     // red
    EXPECT(at(950, 100) == 0x0000FF);    // blue
    EXPECT(at(479, 300) == 0xFF0000 && at(480, 300) == 0x0000FF);
    std::printf("  presenter: %dx%d, corner 0x%06x, red 0x%06x, blue 0x%06x\n", p.target_width(), p.target_height(),
                at(0, 0), at(10, 100), at(950, 100));
}
} // namespace

// A console with users who log in and out and controllers that go away (PadSeats).
struct FakeDevice final : PadDevice {
    std::array<std::int32_t, 4> logged{-1, -1, -1, -1};
    std::array<bool, 4> pad_on{true, true, true, true}; // per place in `logged`
    std::array<std::uint32_t, 4> buttons{};
    int opens = 0, closes = 0;
    int place(std::int32_t user) const {
        for (int i = 0; i < 4; ++i)
            if (logged[i] == user) return i;
        return -1;
    }
    bool users(std::array<std::int32_t, 4> &out) override { out = logged; return true; }
    std::string name(std::int32_t user) override { return "user" + std::to_string(user); }
    std::int32_t open(std::int32_t user) override {
        const int i = place(user);
        if (i < 0 || !pad_on[i]) return -1;
        ++opens;
        return 100 + user;
    }
    int read(std::int32_t handle, PadSample &s) override {
        const int i = place(handle - 100);
        if (i < 0 || !pad_on[i]) { ++closes; return -2; }
        s = PadSample{};
        s.buttons = buttons[i];
        s.connected = true;
        return 1;
    }
    void close(std::int32_t) override { ++closes; }
    std::vector<std::array<int, 3>> ran; // handle, heavy, light
    void motors(std::int32_t handle, std::uint8_t heavy, std::uint8_t light) override { ran.push_back({handle, heavy, light}); }
    std::vector<std::pair<int, int>> lit; // handle, colour
    void light(std::int32_t handle, int rgb) override { lit.emplace_back(handle, rgb); }
};

void test_pad_seats() {
    using namespace std::chrono_literals;
    FakeDevice dev;
    dev.logged = {7, 9, -1, -1};
    dev.buttons = {pad_bits::kCross, pad_bits::kCircle, 0, 0};
    auto t = PadSeats::Clock::time_point{} + 10s;
    PadSeats seats(dev, 7);
    seats.poll(t);         // finds both users, opens both, and reads them at once
    EXPECT(seats.info(0).connected && seats.info(1).connected);
    seats.poll(t + 10ms);  // reads
    EXPECT(seats.count() == 2);
    EXPECT(seats.info(0).id == PadSeats::id_of(7) && seats.info(0).name == "user7" && seats.info(0).connected);
    EXPECT(seats.info(0).profile == "user-7" && seats.initial_id() == PadSeats::id_of(7));
    EXPECT(seats.sample(PadSeats::id_of(9)).buttons == pad_bits::kCircle);
    EXPECT(seats.initial().buttons == pad_bits::kCross);

    // The motors: one user's controller only, stopped by the poll after the time, a new pulse in place of the old.
    seats.rumble(PadSeats::id_of(9), 1.0f, 0.0f, 100, t + 20ms);
    EXPECT(dev.ran.size() == 1 && (dev.ran[0] == std::array<int, 3>{109, 255, 0}));
    seats.rumble(PadSeats::id_of(9), 0.0f, 2.0f, 100, t + 80ms); // never more than the most
    seats.poll(t + 150ms);
    EXPECT(dev.ran.size() == 2 && (dev.ran[1] == std::array<int, 3>{109, 0, 255}));
    seats.poll(t + 190ms);
    seats.poll(t + 200ms);
    EXPECT(dev.ran.size() == 3 && (dev.ran[2] == std::array<int, 3>{109, 0, 0}));
    seats.rumble(PadSeats::id_of(42), 1.0f, 1.0f, 100, t + 200ms); // nobody's
    EXPECT(dev.ran.size() == 3);

    // The light: one user's controller only, told once.
    seats.light(PadSeats::id_of(9), 0x2FBF71);
    seats.light(PadSeats::id_of(9), 0x2FBF71);
    seats.light(PadSeats::id_of(42), 0x2FBF71);
    EXPECT((dev.lit == std::vector<std::pair<int, int>>{{109, 0x2FBF71}}));
    seats.light(PadSeats::id_of(9), -1);
    EXPECT(dev.lit.size() == 2 && (dev.lit[1] == std::pair<int, int>{109, -1}));

    // A third user logs in: found at the next scan (2 s), not before.
    dev.logged[2] = 11;
    dev.buttons[2] = pad_bits::kSquare;
    seats.poll(t + 1s);
    EXPECT(seats.count() == 2);
    seats.poll(t + 2s + 10ms);
    seats.poll(t + 2s + 20ms);
    EXPECT(seats.count() == 3 && seats.sample(PadSeats::id_of(11)).buttons == pad_bits::kSquare);

    // User 9's controller goes off: idle and not connected, then back with the same id.
    dev.pad_on[1] = false;
    seats.poll(t + 3s);
    EXPECT(seats.sample(PadSeats::id_of(9)).buttons == 0 && !seats.info(1).connected);
    dev.pad_on[1] = true;
    seats.poll(t + 4s + 10ms); // reopened after a second
    seats.poll(t + 4s + 20ms);
    EXPECT(seats.sample(PadSeats::id_of(9)).buttons == pad_bits::kCircle && seats.info(1).connected);

    // User 7 logs out: gone, the others keep their ids.
    dev.logged[0] = -1;
    seats.poll(t + 6s + 10ms);
    EXPECT(seats.count() == 2 && seats.sample(PadSeats::id_of(7)).buttons == 0);
    EXPECT(seats.sample(PadSeats::id_of(11)).buttons == pad_bits::kSquare);
}

int main(int argc, char **argv) {
    const bool vulkan = !(argc > 1 && std::strcmp(argv[1], "--no-vulkan") == 0);
    test_pad();
    test_newly_pressed();
    test_pad_seats();
    test_audio();
    test_fit();
    test_modes();
    test_pump();
    if (vulkan) test_presenter();
    std::printf("%s (%d failure(s))\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
