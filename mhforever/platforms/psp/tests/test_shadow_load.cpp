// Two players' shadows at half size when the GPU has no time left (frontend/shadow_load.hpp): a made-up GPU that draws both
// views' pictures one after the other, each at its cost, and falls behind when they take too long.

#include "interpolation_replay.hpp"
#include "shadow_load.hpp"

#include "check.hpp"

#include <algorithm>

using mhf::psp::ShadowLoad;

namespace {

constexpr double kPixels = 1920.0 * 1088.0;

struct Gpu {
    ShadowLoad load;
    int views = 2;
    bool early = true, halved = false;
    double now = 5000.0, free = 5000.0, rate = 120.0; // ms; pictures a second of each view
    double cost[2]{2.2, 2.2};                         // ms a picture with the shadows at half size
    double more = 2.1;                                // on top at full size
    int changes = 0;

    void tell() {
        for (int v = 0; v < views; ++v) load.view(&cost[v], rate, kPixels, early, halved);
    }
    void pause() {
        for (int v = 0; v < views; ++v) load.pause(&cost[v]);
    }
    // Runs for so long; the ms until the shadows' size changed, or -1.
    double run(double ms) {
        double changed = -1.0;
        const double from = now;
        for (; now < from + ms; now += 1000.0 / rate) {
            tell();
            const bool was = load.half();
            for (int v = 0; v < views; ++v) {
                const double begin = std::max(now + v * 1.0, free);
                if (begin > now + 50.0) continue; // too far behind: left out
                free = begin + cost[v] + (was ? 0.0 : more);
                // Drawn while the other's still was: its start is told too early.
                load.frame(v == 1 ? begin - 0.4 : begin, free, true);
            }
            if (load.half() != was) {
                ++changes;
                if (changed < 0.0) changed = now - from;
            }
        }
        return changed;
    }
};

void overload() {
    Gpu gpu; // 4.3 ms a picture, twice, 120 times a second: 103 %
    const double after = gpu.run(3000.0);
    MHF_CHECK(gpu.load.half() && gpu.changes == 1 && after > 400.0 && after < 900.0);
    // It stays: at full size it would not fit, however long the wait and whatever is loaded.
    gpu.run(60000.0);
    gpu.pause();
    gpu.run(10000.0);
    MHF_CHECK(gpu.load.half() && gpu.changes == 1);
    // One view alone can be too much for both.
    Gpu uneven;
    uneven.cost[0] = 4.5, uneven.cost[1] = 0.8;
    uneven.run(3000.0);
    MHF_CHECK(uneven.load.half());
}

void time_to_spare() {
    Gpu gpu; // 2.9 ms: 70 %
    gpu.cost[0] = gpu.cost[1] = 0.8;
    gpu.run(30000.0);
    MHF_CHECK(!gpu.load.half() && gpu.changes == 0);
    MHF_CHECK(!gpu.load.late()); // late flips are not the GPU's
    // A hitch is no load.
    gpu.cost[0] = 40.0;
    gpu.run(100.0);
    gpu.cost[0] = 0.8;
    gpu.run(5000.0);
    MHF_CHECK(gpu.changes == 0);
}

void back() {
    Gpu gpu;
    gpu.run(2000.0);
    MHF_CHECK(gpu.load.half());
    // Between the two: at full size 86 %. No change, with a zone loaded or without.
    gpu.cost[0] = gpu.cost[1] = 1.5;
    gpu.run(60000.0);
    gpu.pause();
    gpu.run(5000.0);
    MHF_CHECK(gpu.load.half() && gpu.changes == 1);
    // Room to spare: amid the game only after 20 s of it.
    gpu.cost[0] = gpu.cost[1] = 0.8;
    double after = gpu.run(60000.0);
    MHF_CHECK(!gpu.load.half() && after > 19000.0 && after < 22000.0);
    // Too early: the next wait is twice as long.
    gpu.cost[0] = gpu.cost[1] = 2.2;
    gpu.run(2000.0);
    MHF_CHECK(gpu.load.half());
    gpu.cost[0] = gpu.cost[1] = 0.8;
    after = gpu.run(60000.0);
    MHF_CHECK(!gpu.load.half() && after > 38000.0 && after < 42000.0);
    // After a loading screen at once.
    gpu.cost[0] = gpu.cost[1] = 2.2;
    gpu.run(2000.0);
    gpu.run(1000.0);
    gpu.cost[0] = gpu.cost[1] = 0.8;
    // Not when only one player's zone was loading: the other would see it.
    gpu.load.pause(&gpu.cost[0]);
    gpu.run(5000.0);
    MHF_CHECK(gpu.load.half());
    gpu.pause();
    after = gpu.run(5000.0);
    MHF_CHECK(!gpu.load.half() && after < 1200.0);
    // A load that swings every five seconds does not make the size swing with it.
    Gpu swings;
    for (int i = 0; i < 40; ++i) {
        swings.cost[0] = swings.cost[1] = i % 2 == 0 ? 2.2 : 0.8;
        swings.run(5000.0);
    }
    MHF_CHECK(swings.changes == 1);
    // A GPU for which the full size takes more than it does on the console: what was measured counts.
    Gpu slow;
    slow.cost[0] = slow.cost[1] = 1.0, slow.more = 3.5;
    slow.run(60000.0);
    MHF_CHECK(slow.load.half() && slow.changes == 1);
}

void late_flips() {
    using mhf::psp::interpolation::LateFlips;
    // A PC: busy alone is no reason (it may have clocked down), late flips with it are. The shadows give way, the pictures stay.
    Gpu gpu;
    gpu.early = false;
    gpu.run(3000.0);
    MHF_CHECK(!gpu.load.half());
    LateFlips first, second;
    int fewest = 4;
    const auto instead = [&] { return gpu.load.late(); };
    for (int i = 0; i < 12; ++i) fewest = std::min({fewest, first.limit(50.0, 4, true, instead), second.limit(50.0, 4, true, instead)});
    MHF_CHECK(gpu.load.half() && fewest == 4 && !first.holding() && !second.holding()); // the other view's come right after: the same cause
    // Not enough: then the pictures go.
    gpu.run(2000.0);
    for (int i = 0; i < 12; ++i) fewest = std::min(fewest, first.limit(50.0, 4, true, instead));
    MHF_CHECK(fewest == 2 && first.holding());
    // A GPU too slow at half size too, so slow that few pictures come: the same, the shadows are the reason only once.
    for (const double cost : {4.0, 11.0, 14.0}) {
        ShadowLoad load;
        LateFlips flips;
        const int views[2]{};
        double at = 5000.0;
        int last = 4;
        for (int i = 0; i < 1500; ++i) {
            for (const int &v : views) load.view(&v, 120.0, kPixels, false, flips.holding());
            const double took = cost + (load.half() ? 0.0 : 2.1);
            load.frame(at, at + took, true);
            at += took;
            if (i % 8 == 7) last = flips.limit(50.0, 4, true, [&] { return load.late(); });
        }
        MHF_CHECK(load.half() && !load.late() && last == 2);
    }
    first.give_back();
    MHF_CHECK(!first.holding() && first.limit(33.4, 4, true, instead) == 4);
    // The pictures went first (nothing was known of the GPU yet): it has time then, but not for all of them.
    Gpu fewer;
    fewer.early = false, fewer.halved = true;
    for (int i = 0; i < 200; ++i) {
        fewer.tell();
        const double at = 5000.0 + i * 1000.0 / 60.0;
        fewer.load.frame(at, at + 4.3, true);
        fewer.load.frame(at + 5.0, at + 9.3, true);
    }
    MHF_CHECK(fewer.load.half());
}

void views() {
    ShadowLoad load; // nobody at full size: nothing to do
    for (int i = 0; i < 500; ++i) load.frame(i * 8.0, i * 8.0 + 8.0, true);
    MHF_CHECK(!load.half() && !load.late());
    Gpu gpu;
    gpu.run(2000.0);
    MHF_CHECK(gpu.load.half());
    gpu.load.leave(&gpu.cost[0]);
    MHF_CHECK(gpu.load.half()); // the other view still is
    gpu.load.leave(&gpu.cost[1]);
    MHF_CHECK(!gpu.load.half());
    // A menu: a picture now and then, however long it takes, says nothing.
    Gpu menu;
    menu.tell();
    for (int i = 0; i < 200; ++i) menu.load.frame(i * 33.0, i * 33.0 + 32.0, true);
    MHF_CHECK(!menu.load.half());
    // An end read as before its start, so ages after it: left out.
    Gpu wrong;
    wrong.run(1000.0);
    wrong.load.frame(wrong.now, wrong.now + 1.8e13, true);
    wrong.run(2000.0);
    MHF_CHECK(wrong.load.half() && wrong.changes == 1);
    // The GPU's clock starts again.
    gpu.now = gpu.free = 100.0;
    gpu.run(2000.0);
    MHF_CHECK(gpu.load.half());
}

} // namespace

int main() {
    overload();
    time_to_spare();
    back();
    late_flips();
    views();
    return mhf::test::finish("shadow load");
}
