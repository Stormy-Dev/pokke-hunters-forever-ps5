// Split screen without Vulkan: where each player's picture goes in the window (split_layout.hpp), and the four slots a
// renderer hands its pictures to the compositor through (picture_slots.hpp), alone and with a renderer and a compositor
// on threads of their own. The slots' pixels are plain values: a slot drawn into while held would be a data race,
// which ThreadSanitizer reports, and a wrong picture, which the checks report.

#include "picture_slots.hpp"
#include "split_layout.hpp"

#include "check.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <vector>

namespace {

using mhf::psp::PictureSlots;
using mhf::psp::ViewRect;

void layouts() {
    using mhf::psp::split_layout;
    MHF_CHECK(split_layout(1, 1920, 1080) == (std::vector<ViewRect>{{0, 0, 1920, 1080}}));
    MHF_CHECK(split_layout(2, 1920, 1080) == (std::vector<ViewRect>{{0, 0, 1920, 540}, {0, 540, 1920, 540}}));
    MHF_CHECK(split_layout(2, 1920, 1080, true) == (std::vector<ViewRect>{{0, 0, 960, 1080}, {960, 0, 960, 1080}}));
    MHF_CHECK(split_layout(3, 3840, 2160) ==
              (std::vector<ViewRect>{{0, 0, 1920, 1080}, {1920, 0, 1920, 1080}, {0, 1080, 1920, 1080}}));
    MHF_CHECK(mhf::psp::split_status_panel(3, 3840, 2160) == (ViewRect{1920, 1080, 1920, 1080}));
    MHF_CHECK(mhf::psp::split_status_panel(4, 3840, 2160) == ViewRect{});
    MHF_CHECK(split_layout(4, 3840, 2160).size() == 4u);
    // Odd sizes: no gaps, no overlap, the extra pixel to the right and bottom.
    const auto odd = split_layout(4, 1921, 1081);
    MHF_CHECK(odd[0] == (ViewRect{0, 0, 960, 540}));
    MHF_CHECK(odd[3] == (ViewRect{960, 540, 961, 541}));
    const auto stacked = split_layout(2, 7, 5);
    MHF_CHECK(stacked[0].height + stacked[1].height == 5 && stacked[1].y == stacked[0].height);
    // Out of range: clamped, never empty.
    MHF_CHECK(split_layout(0, 100, 100).size() == 1u);
    MHF_CHECK(split_layout(9, 100, 100).size() == 4u);
    MHF_CHECK(split_layout(1, -5, 10)[0] == (ViewRect{0, 0, 0, 10}));
    // The border inset, never below 1x1.
    MHF_CHECK(mhf::psp::inset({10, 20, 100, 50}, 2) == (ViewRect{12, 22, 96, 46}));
    MHF_CHECK(mhf::psp::inset({0, 0, 3, 3}, 5) == (ViewRect{1, 1, 1, 1}));
    MHF_CHECK(mhf::psp::inset({0, 0, 1, 1}, 5) == (ViewRect{0, 0, 1, 1}));
}

void slots_alone() {
    PictureSlots s;
    MHF_CHECK(s.latch().slot == -1 && s.serial() == 0); // nothing published yet
    const int a = s.acquire();
    MHF_CHECK(a >= 0);
    MHF_CHECK(s.acquire() == a); // not published (a failed submit): the same slot again
    s.publish(a);
    MHF_CHECK(s.serial() == 1);
    const PictureSlots::Latched held = s.latch();
    MHF_CHECK(held.slot == a && held.serial == 1);
    // Latest and held: the renderer gets another slot, and the oldest of those that are neither.
    const int b = s.acquire();
    MHF_CHECK(b >= 0 && b != a);
    s.publish(b);
    const int c = s.acquire();
    MHF_CHECK(c >= 0 && c != a && c != b);
    s.publish(c);
    const int d = s.acquire();
    MHF_CHECK(d >= 0 && d != a && d != b && d != c);
    s.publish(d);
    MHF_CHECK(s.acquire() == b); // a is held, d is the latest, c may still wait for its turn
    s.publish(b);
    // The compositor holding two more slots (more than it may) leaves none: show nothing rather than draw into them.
    const PictureSlots::Latched second = s.latch();
    MHF_CHECK(second.slot == b && second.serial == 5);
    MHF_CHECK(s.acquire() == c);
    s.publish(c);
    MHF_CHECK(s.latch().slot == c);
    MHF_CHECK(s.acquire() == d);
    s.publish(d);
    MHF_CHECK(s.acquire() == -1);
    s.release(a);
    MHF_CHECK(s.acquire() == a);
    s.release(b);
    s.release(b); // too many releases are ignored
    s.release(7);
    s.publish(-1);
    MHF_CHECK(s.serial() == 7);
}

// What the display got: 1, 2, 2, 4 (3 never shown), with the waits of the first times only.
void pictures_counted() {
    mhf::psp::PictureCount c;
    c.take(0, 5.0); // nothing published yet
    MHF_CHECK(c.taken == 0);
    c.take(1, 2.0);
    c.take(2, 4.0);
    c.take(2, 12.0);
    c.take(4, 3.0);
    MHF_CHECK(c.taken == 4 && c.again == 1 && c.left_out == 1 && c.different() == 3);
    MHF_CHECK(c.waited_ms == 9.0 && c.longest_ms == 4.0);
    c.restart(); // the next line's counts go on from picture 4
    c.take(4, 11.0);
    c.take(5, 1.0);
    MHF_CHECK(c.taken == 2 && c.again == 1 && c.left_out == 0 && c.waited_ms == 1.0);
    MHF_CHECK(c.turning == 0);
    c.take(5, 9.0, true); // while the view turns: counted apart as well
    c.take(8, 1.0, true);
    MHF_CHECK(c.taken == 4 && c.again == 2 && c.left_out == 2);
    MHF_CHECK(c.turning == 2 && c.turning_again == 1 && c.turning_left_out == 2);
    c.restart();
    MHF_CHECK(c.serial == 8 && c.turning == 0 && c.turning_again == 0 && c.turning_left_out == 0);

    // Late is a picture whose forerunner stayed longer than usual, not each one of a game at half the display's rate.
    mhf::psp::PictureCount half;
    std::uint64_t at = 0;
    int late = 0;
    const auto show = [&](int times) { ++at; for (int i = 0; i < times; ++i) late += half.take(at, 1.0) ? 1 : 0; };
    for (int i = 0; i < 20; ++i) show(2);
    MHF_CHECK(late == 0);
    show(3);
    show(2);
    MHF_CHECK(late == 1);
    for (int i = 0; i < 20; ++i) show(1);
    MHF_CHECK(late == 1);
    show(2);
    half.restart(); // a new line in the log in between
    show(1);
    MHF_CHECK(late == 2);
}

// A renderer at four pictures a flip and a compositor at the display's rate, in made-up time. How long after its moment each
// picture was done is as measured on a console with four players: the three between two flips take time to draw, the flip's
// own hardly any. Every phase between the two clocks is tried.
struct Shown {
    mhf::psp::PictureCount count, worst; // of all phases; of the phase with the most shown again
    std::uint32_t backwards{};
    double newest_behind{}; // the longest a taken picture was behind the newest one published, ms
    std::array<std::uint32_t, 8> stayed{}; // for how many of the display's pictures each was shown
};

Shown show_all(mhf::psp::PictureOrder order, int per_flip, double hitch_at = -1.0) {
    using Clock = PictureSlots::Clock;
    using ms = std::chrono::duration<double, std::milli>;
    constexpr double kPeriod = 1000.0 / 119.88, kFlip = 4.0 * kPeriod;
    constexpr std::array<double, 11> kBetween{2.4, 2.6, 2.1, 3.0, 2.5, 3.4, 2.2, 2.7, 3.9, 2.5, 2.3}, kOwn{1.4, 1.5, 1.1, 1.9, 1.4, 2.6, 1.3, 1.5, 1.2, 1.6, 1.4};
    constexpr std::array<double, 7> kArrives{0.0, 0.12, -0.1, 0.05, -0.15, 0.1, -0.02};
    const Clock::time_point zero = Clock::time_point{} + std::chrono::hours(1);
    const auto at = [&](double t) { return zero + std::chrono::duration_cast<Clock::duration>(ms(t)); };
    Shown all;
    for (int phase = 0; phase < 40; ++phase) {
        PictureSlots s;
        mhf::psp::PictureCount c;
        struct Picture {
            double meant, done;
        };
        std::vector<Picture> pictures;
        double moved = 0.0;
        for (std::size_t flip = 0; flip < 600; ++flip) {
            if (hitch_at >= 0.0 && flip == 300) moved = hitch_at; // this flip came late, and all after it with it
            for (int i = 0; i < per_flip; ++i) {
                const std::size_t n = flip * 4 + static_cast<std::size_t>(i);
                const double meant = 20.0 + static_cast<double>(flip) * kFlip + kArrives[flip % 7] + i * kFlip / per_flip + moved;
                pictures.push_back({meant, meant + (i + 1 < per_flip ? kBetween[n % 11] : kOwn[n % 11])});
            }
        }
        std::size_t next = 0;
        int held = -1;
        std::uint32_t stays = 0;
        std::uint64_t last = 0;
        std::vector<double> done_at{0.0};
        for (double t = 60.0 + phase * kPeriod / 40.0; t < 19900.0; t += kPeriod) {
            for (; next < pictures.size() && pictures[next].done <= t; ++next) {
                const int slot = s.acquire();
                MHF_CHECK(slot >= 0);
                s.publish(slot, at(pictures[next].done), at(pictures[next].meant));
                done_at.push_back(pictures[next].done);
            }
            s.release(held);
            const PictureSlots::Latched l = s.latch(order, at(t));
            held = l.slot;
            if (l.serial < last) ++all.backwards;
            if (l.serial == last) ++stays;
            else {
                if (last != 0) ++all.stayed[std::min<std::uint32_t>(stays, 7u)];
                stays = 1;
            }
            last = l.serial;
            c.take(l.serial, t - done_at[static_cast<std::size_t>(l.serial)]);
            all.newest_behind = std::max(all.newest_behind, done_at.back() - done_at[static_cast<std::size_t>(l.serial)]);
        }
        if (c.again > all.worst.again) all.worst = c;
        all.count.taken += c.taken, all.count.again += c.again, all.count.left_out += c.left_out;
        all.count.waited_ms += c.waited_ms, all.count.longest_ms = std::max(all.count.longest_ms, c.longest_ms);
    }
    return all;
}

void told(const char *what, const Shown &s) {
    std::printf("%s: again %.2f %% (worst phase %.1f %%), never shown %.2f %%, waited %.1f ms (longest %.1f)\n", what, 100.0 * s.count.again / s.count.taken,
                100.0 * s.worst.again / std::max(s.worst.taken, 1u), 100.0 * s.count.left_out / s.count.taken, s.count.waited_ms / s.count.different(),
                s.count.longest_ms);
}

void orders() {
    using mhf::psp::PictureOrder;
    const Shown newest = show_all(PictureOrder::Newest, 4), time = show_all(PictureOrder::AtTheirTime, 4);
    told("newest", newest);
    told("at their time", time);
    MHF_CHECK(newest.backwards == 0 && time.backwards == 0);
    MHF_CHECK(newest.count.again * 50u > newest.count.taken); // the fault: more than 2 % twice
    MHF_CHECK(time.count.again * 4u < newest.count.again);
    MHF_CHECK(time.count.waited_ms / time.count.different() < newest.count.waited_ms / newest.count.different() + 3.0);
    // In turn: whatever the phase, hardly one twice, and at most one picture behind the newest.
    const Shown turn = show_all(PictureOrder::InTurn, 4);
    told("in turn", turn);
    MHF_CHECK(turn.backwards == 0);
    MHF_CHECK(turn.worst.again * 200u < turn.worst.taken && turn.count.again * 1000u < turn.count.taken);
    MHF_CHECK(turn.count.left_out * 1000u < turn.count.taken);
    MHF_CHECK(turn.newest_behind < 11.5); // a picture's time, and how much later than it the newest was done
    // A flip 45 ms after the one before, and all after it: one gap, and nothing waits longer for it.
    const Shown late = show_all(PictureOrder::InTurn, 4, 11.7);
    told("in turn, a late flip", late);
    MHF_CHECK(late.backwards == 0 && late.worst.again <= turn.worst.again + 3u);
    MHF_CHECK(late.count.waited_ms / late.count.different() < turn.count.waited_ms / turn.count.different() + 1.0);
    // 60 pictures a second: each for two of the display's, not for one and three.
    const Shown half = show_all(PictureOrder::InTurn, 2);
    std::printf("60 a second, in turn: for 1/2/3 of the display's pictures %u %u %u\n", half.stayed[1], half.stayed[2], half.stayed[3]);
    MHF_CHECK(half.backwards == 0 && half.count.left_out == 0);
    MHF_CHECK((half.stayed[1] + half.stayed[3]) * 20u < half.stayed[2]);
    // A picture without a moment (a menu, a panel) shows as it comes; one far too late at once.
    PictureSlots s;
    const auto t = PictureSlots::Clock::now();
    s.publish(s.acquire(), t);
    MHF_CHECK(s.latch(PictureOrder::AtTheirTime, t).serial == 1);
    s.publish(s.acquire(), t, t - std::chrono::milliseconds(30));
    MHF_CHECK(s.latch(PictureOrder::AtTheirTime, t).serial == 2);
}

// A renderer and a compositor on threads of their own: every picture the compositor latches is whole (the renderer
// never draws into a slot that is the latest or held), and pictures come in order.
void slots_threads(mhf::psp::PictureOrder order) {
    PictureSlots s;
    constexpr int kPictures = 20000;
    constexpr int kPixels = 64;
    std::array<std::array<std::uint64_t, kPixels>, PictureSlots::kSlots> pixels{}; // plain: races are bugs
    std::atomic<bool> done{false};
    int none = 0, torn = 0, backwards = 0, latched = 0;
    std::thread renderer([&] {
        for (std::uint64_t picture = 1; picture <= kPictures; ++picture) {
            const int slot = s.acquire();
            if (slot < 0) {
                ++none;
                --picture;
                std::this_thread::yield();
                continue;
            }
            for (std::uint64_t &p : pixels[static_cast<std::size_t>(slot)]) p = picture;
            s.publish(slot);
        }
        done = true;
    });
    std::thread compositor([&] {
        std::uint64_t last = 0;
        while (!done.load() || latched == 0) {
            const PictureSlots::Latched l = s.latch(order, PictureSlots::Clock::now());
            if (l.slot < 0) continue;
            ++latched;
            if (l.serial < last) ++backwards;
            last = l.serial;
            // Read it a few times, as the GPU would until the compositor's fence: it must not change.
            for (int pass = 0; pass < 3; ++pass) {
                for (const std::uint64_t p : pixels[static_cast<std::size_t>(l.slot)]) {
                    if (p != l.serial) ++torn;
                }
            }
            s.release(l.slot);
        }
    });
    renderer.join();
    compositor.join();
    MHF_CHECK(none == 0);
    MHF_CHECK(torn == 0);
    MHF_CHECK(backwards == 0);
    MHF_CHECK(latched > 0);
    MHF_CHECK(s.serial() == kPictures);
    std::printf("slots: %d pictures, %d latched by the compositor\n", kPictures, latched);
}

} // namespace

int main() {
    layouts();
    slots_alone();
    pictures_counted();
    orders();
    slots_threads(mhf::psp::PictureOrder::Newest);
    slots_threads(mhf::psp::PictureOrder::InTurn);
    return mhf::test::finish("split screen");
}
