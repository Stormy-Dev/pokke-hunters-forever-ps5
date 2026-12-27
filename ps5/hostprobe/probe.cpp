// SPDX-License-Identifier: GPL-3.0-or-later
// MHForever-PS5 host probe (T2): MHForever's host interface on the console, without a game. Opens the PS5 host
// (ps5/host/ps5_host.cpp) through host::make_host() as the frontend does, then for up to 60 s draws a 480x272 picture
// the way the software renderer hands it over: a moving bar (smoothness), a box per pad button that lights while held,
// both sticks as dots. Cross plays a 440 Hz tone through the host's audio queue. Options + touchpad held 1 s ends it.
// Logged: display bring-up, present timing every 5 s, every change of the pad, the audio queue level.
#include "title_log.hpp"

#include "host/host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

extern "C" void ps5_crash_set_step(const char *step);
void probe_pads(); // pads.cpp

using mhf::ps5::tlog;
using Clock = std::chrono::steady_clock;

namespace {

constexpr int W = 480, H = 272;
constexpr int kAudioRate = 44100;

std::uint32_t rgb(int r, int g, int b) { // ABGR8888, R in the low byte
    return 0xFF000000u | static_cast<std::uint32_t>(b) << 16 | static_cast<std::uint32_t>(g) << 8 | static_cast<std::uint32_t>(r);
}

void box(std::vector<std::uint32_t> &f, int x, int y, int w, int h, std::uint32_t c) {
    for (int j = std::max(0, y); j < std::min(H, y + h); ++j)
        for (int i = std::max(0, x); i < std::min(W, x + w); ++i) f[static_cast<std::size_t>(j) * W + i] = c;
}

std::string describe(const mhf::host::GamepadState &g) {
    std::string s;
    auto add = [&](bool on, const char *name) {
        if (on) (s += name) += ' ';
    };
    add(g.south, "south");
    add(g.east, "east");
    add(g.west, "west");
    add(g.north, "north");
    add(g.left_shoulder, "L");
    add(g.right_shoulder, "R");
    add(g.start, "start");
    add(g.select, "select");
    add(g.guide, "guide");
    add(g.up, "up");
    add(g.down, "down");
    add(g.left, "left");
    add(g.right, "right");
    char sticks[96];
    std::snprintf(sticks, sizeof sticks, "| left %.2f %.2f right %.2f %.2f", g.left_x, g.left_y, g.right_x, g.right_y);
    return s + sticks;
}

} // namespace

extern "C" int mhf_title_main(const char *data_dir, const char *title_dir) {
    const bool piped = mhf::ps5::title_log_init(MHF_LOG_HOST);
    tlog("MHForever-PS5 host probe T2, build %s", MHF_BUILD_ID);
    tlog("info title dir %s, data dir %s, stdio piped %d", title_dir, data_dir, piped);

    ps5_crash_set_step("pads");
    // probe_pads(); the host now reads every user's controller itself (pad_seats.hpp)

    ps5_crash_set_step("host open");
    auto host = mhf::host::make_host();
    mhf::host::HostOptions options;
    options.title = "Pokke Hunters Host Probe";
    options.audio_rate = kAudioRate;
    if (!host->open(options)) {
        tlog("FAIL host open");
        mhf::ps5::title_log_flush();
        return 1;
    }
    int pw = 0, ph = 0;
    host->window_pixel_size(pw, ph);
    tlog("PASS host open: %dx%d", pw, ph);
    host->set_padmap({});

    ps5_crash_set_step("loop");
    std::vector<std::uint32_t> frame(static_cast<std::size_t>(W) * H);
    std::vector<std::int16_t> audio;
    const auto start = Clock::now();
    auto window_start = start;
    double phase = 0.0;
    long frames = 0, window_frames = 0;
    double present_sum = 0, present_max = 0, gap_max = 0;
    auto last_present = start;
    std::string last_pad;
    std::uint64_t seat_ids[mhf::host::kMaxSeats]{};
    std::string last_seat[mhf::host::kMaxSeats];
    Clock::time_point quit_held{};
    bool quit = false;

    while (!quit && Clock::now() - start < std::chrono::seconds(60)) {
        if (!host->poll()) break;
        const auto g = host->input();
        const std::string pad = describe(g);
        if (pad != last_pad) {
            tlog("pad %s", pad.c_str());
            last_pad = pad;
        }
        // Split screen: every logged-in user's controller takes the next seat; each seat is logged on its own.
        for (int i = 0; i < host->gamepad_count() && i < mhf::host::kMaxSeats; ++i) {
            const auto info = host->gamepad(i);
            if (info.id != 0 && seat_ids[i] != info.id) {
                host->set_seat(i, info.id);
                seat_ids[i] = info.id;
                tlog("seat %d: controller %llu (%s)", i, static_cast<unsigned long long>(info.id), info.name.c_str());
            }
        }
        for (int i = 0; i < mhf::host::kMaxSeats; ++i) {
            const std::string sp = describe(host->seat_input(i));
            if (sp != last_seat[i]) {
                tlog("seat %d input %s", i, sp.c_str());
                last_seat[i] = sp;
            }
        }
        if (g.start && g.guide) {
            if (quit_held == Clock::time_point{}) quit_held = Clock::now();
            if (Clock::now() - quit_held > std::chrono::seconds(1)) quit = true;
        } else {
            quit_held = {};
        }

        // The picture: grey ramp, a bar sweeping across once per second, the pad.
        const double t = std::chrono::duration<double>(Clock::now() - start).count();
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) frame[static_cast<std::size_t>(y) * W + x] = rgb(x * 255 / W / 3, 20, y * 255 / H / 3);
        box(frame, static_cast<int>(std::fmod(t, 1.0) * (W - 8)), 0, 8, 24, rgb(255, 255, 255));
        box(frame, 0, H - 2, W, 2, rgb(255, 0, 0)); // the bottom edge: must be visible
        box(frame, 0, 24, 2, H - 26, rgb(0, 255, 0));  // the left edge
        const bool buttons[] = {g.south, g.east, g.west, g.north, g.left_shoulder, g.right_shoulder, g.start,
                                g.select, g.guide, g.up, g.down, g.left, g.right};
        for (int i = 0; i < 13; ++i)
            box(frame, 20 + i * 34, 60, 28, 28, buttons[i] ? rgb(255, 220, 0) : rgb(60, 60, 70));
        box(frame, 60, 120, 120, 120, rgb(40, 40, 50));
        box(frame, 300, 120, 120, 120, rgb(40, 40, 50));
        box(frame, 60 + 56 + static_cast<int>(g.left_x * 56), 120 + 56 + static_cast<int>(g.left_y * 56), 8, 8, rgb(0, 200, 255));
        box(frame, 300 + 56 + static_cast<int>(g.right_x * 56), 120 + 56 + static_cast<int>(g.right_y * 56), 8, 8, rgb(255, 80, 200));

        // Sound: keep ~50 ms queued; a tone while south is held, silence otherwise.
        const std::size_t queued = host->queued_audio_frames();
        const std::size_t want = kAudioRate / 20;
        if (queued < want) {
            const std::size_t n = want - queued;
            audio.resize(n * 2);
            for (std::size_t i = 0; i < n; ++i) {
                const auto v = g.south ? static_cast<std::int16_t>(6000.0 * std::sin(phase)) : std::int16_t{0};
                phase += 2.0 * M_PI * 440.0 / kAudioRate;
                audio[i * 2] = v;
                audio[i * 2 + 1] = v;
            }
            phase = std::fmod(phase, 2.0 * M_PI);
            host->queue_audio(audio.data(), n);
        }

        const auto p0 = Clock::now();
        host->present(frame.data(), W, H, W);
        const auto p1 = Clock::now();
        const double ms = std::chrono::duration<double, std::milli>(p1 - p0).count();
        const double gap = std::chrono::duration<double, std::milli>(p1 - last_present).count();
        last_present = p1;
        present_sum += ms;
        present_max = std::max(present_max, ms);
        if (frames > 0) gap_max = std::max(gap_max, gap);
        ++frames;
        ++window_frames;
        if (p1 - window_start >= std::chrono::seconds(5)) {
            const double secs = std::chrono::duration<double>(p1 - window_start).count();
            tlog("frames %.2f fps, present avg %.2f ms max %.2f ms, longest gap %.2f ms, audio queued %zu", window_frames / secs,
                 present_sum / window_frames, present_max, gap_max, host->queued_audio_frames());
            window_start = p1;
            window_frames = 0;
            present_sum = present_max = gap_max = 0;
        }
    }
    tlog("==== host probe T2 done: %ld frames, %s", frames, quit ? "ended by Options + touchpad" : "60 s over");
    ps5_crash_set_step("host close");
    host.reset();
    mhf::ps5::title_log_flush();
    return 0;
}
