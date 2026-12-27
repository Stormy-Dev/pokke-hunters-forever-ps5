// The process's helper threads for the drawing threads (frontend/helper_pool.*): how many for how many renderers, every
// task run exactly once with one caller and with several at once, a caller that never waits for a helper that has not
// started, the count following the renderers alive, and the pool ending with the last of them.

#include "helper_pool.hpp"

#include "check.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

namespace {

using namespace mhf::psp::interpolation;

// task(0) .. task(count - 1) each ran exactly once.
bool each_once(HelperPool &pool, std::size_t count) {
    std::vector<std::atomic<int>> runs(count);
    pool.run(count, [&](std::size_t k) { runs[k].fetch_add(1); });
    bool once = true;
    for (auto &r : runs) once = once && r.load() == 1;
    return once;
}

} // namespace

int main() {
    // The budget: one renderer keeps what it always had (up to three helpers, two threads left for it and the game),
    // more renderers share a few more, never past the cores beside their own threads.
    MHF_CHECK(helper_budget(0, 16) == 0);
    MHF_CHECK(helper_budget(1, 0) == 0);
    MHF_CHECK(helper_budget(1, 2) == 0);
    MHF_CHECK(helper_budget(1, 3) == 1);
    MHF_CHECK(helper_budget(1, 4) == 2);
    MHF_CHECK(helper_budget(1, 5) == 3);
    MHF_CHECK(helper_budget(1, 16) == 3);
    MHF_CHECK(helper_budget(2, 16) == 4);
    MHF_CHECK(helper_budget(4, 16) == 6);
    MHF_CHECK(helper_budget(4, 13) == 5);
    MHF_CHECK(helper_budget(4, 10) == 2);
    MHF_CHECK(helper_budget(4, 8) == 0);
    // As before for one renderer: the caller and min(3, cores - 2) helpers.
    bool as_before = true;
    for (std::size_t cores = 1; cores <= 64; ++cores) {
        const std::size_t before = cores >= 3 ? std::min<std::size_t>(4, cores - 1) - 1 : 0;
        as_before = as_before && helper_budget(1, cores) == before;
    }
    MHF_CHECK(as_before);

    // One caller: every task once, with fewer, as many and more tasks than helpers; none, and no helpers.
    {
        HelperPool pool(3);
        bool once = true;
        for (std::size_t round = 0; round < 300; ++round) once = once && each_once(pool, 1 + round % 9);
        MHF_CHECK(once);
        MHF_CHECK(pool.threads() == 3);
        pool.run(0, [](std::size_t) { MHF_CHECK(false); });
        HelperPool none(0);
        MHF_CHECK(each_once(none, 5));
        MHF_CHECK(none.threads() == 0);
    }

    // The caller does not wait for helpers that have not started: with the only helper busy for a long while (another
    // caller's task), a second caller runs all of its own tasks itself and returns at once.
    {
        HelperPool pool(1);
        std::atomic<bool> busy{false}, release{false};
        std::thread first([&] {
            pool.run(2, [&](std::size_t k) {
                if (k == 0) return;
                busy = true;
                while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            });
        });
        while (!busy.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const auto t0 = std::chrono::steady_clock::now();
        MHF_CHECK(each_once(pool, 8));
        MHF_CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
        release = true;
        first.join();
    }

    // Several callers at once (four drawing threads), each with its own tasks: every one of them once, many times over.
    {
        HelperPool pool(5);
        std::atomic<bool> right{true};
        std::vector<std::thread> callers;
        for (int c = 0; c < 4; ++c) {
            callers.emplace_back([&, c] {
                for (int round = 0; round < 500; ++round) {
                    if (!each_once(pool, 1 + static_cast<std::size_t>((round + c) % 11))) right = false;
                }
            });
        }
        for (std::thread &t : callers) t.join();
        MHF_CHECK(right.load());
        // Fewer helpers from now on: the work still all runs (by the caller when no helper takes it).
        pool.set_helpers(1);
        MHF_CHECK(pool.helpers() == 1);
        bool once = true;
        for (int round = 0; round < 100; ++round) once = once && each_once(pool, 6);
        MHF_CHECK(once);
        pool.set_helpers(0);
        MHF_CHECK(each_once(pool, 6));
    }

    // Work in the background: a helper does it while the caller goes on, the caller does it at finish() when no helper
    // took it (none free, or none at all), and posting again first finishes the work before; each piece runs once.
    {
        HelperPool pool(2);
        HelperPool::Background work;
        std::atomic<bool> release{false}, started{false};
        std::atomic<int> runs{0};
        std::thread::id ran_on;
        pool.post(work, [&] {
            ran_on = std::this_thread::get_id();
            started = true;
            while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            runs.fetch_add(1);
        });
        MHF_CHECK(work.pending());
        // post returned at once; a helper takes the work and waits for `release` there
        while (!started.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        MHF_CHECK(pool.busy(work) && runs.load() == 0);
        release = true;
        pool.finish(work);
        MHF_CHECK(runs.load() == 1 && !work.pending() && !pool.busy(work));
        MHF_CHECK(ran_on != std::this_thread::get_id());
        bool each = true;
        for (int round = 0; round < 300; ++round) {
            int count = 0;
            pool.post(work, [&] { ++count; });
            if (round % 2 == 0) pool.post(work, [&] { ++count; }); // finishes the one before
            pool.finish(work);
            pool.finish(work); // nothing more
            each = each && count == (round % 2 == 0 ? 2 : 1);
        }
        MHF_CHECK(each);
        // With patience: a free helper takes the work while the caller waits; with the only helper busy, the caller
        // does it itself once the time has passed.
        {
            HelperPool one(1);
            std::thread::id on;
            one.post(work, [&] { on = std::this_thread::get_id(); });
            one.finish(work, std::chrono::seconds(5));
            MHF_CHECK(on != std::thread::id{} && on != std::this_thread::get_id());
            std::atomic<bool> held{false}, let_go{false};
            std::thread other([&] {
                one.run(2, [&](std::size_t k) {
                    if (k == 0) { // the caller's: so task 1 is the helper's
                        while (!held.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        return;
                    }
                    held = true;
                    while (!let_go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                });
            });
            while (!held.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            one.post(work, [&] { on = std::this_thread::get_id(); });
            const auto t0 = std::chrono::steady_clock::now();
            one.finish(work, std::chrono::milliseconds(20));
            MHF_CHECK(on == std::this_thread::get_id());
            MHF_CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(20));
            let_go = true;
            other.join();
        }
        HelperPool none(0);
        int count = 0;
        none.post(work, [&] { ++count; });
        MHF_CHECK(count == 0 && !none.busy(work));
        none.finish(work);
        MHF_CHECK(count == 1 && none.threads() == 0);
    }

    // The handles: the count of helpers follows the handles alive (helper_budget), one pool for all of them, the work
    // runs through each; the last handle ends the pool and a new one starts another.
    {
        const std::size_t cores = std::thread::hardware_concurrency();
        auto a = std::make_unique<TaskPool>();
        MHF_CHECK(a->lanes() == helper_budget(1, cores) + 1);
        {
            TaskPool b, c, d;
            MHF_CHECK(a->lanes() == helper_budget(4, cores) + 1);
            MHF_CHECK(d.lanes() == a->lanes());
            std::vector<std::atomic<int>> runs(7);
            b.run(runs.size(), [&](std::size_t k) { runs[k].fetch_add(1); });
            bool once = true;
            for (auto &r : runs) once = once && r.load() == 1;
            MHF_CHECK(once);
        }
        MHF_CHECK(a->lanes() == helper_budget(1, cores) + 1);
        a.reset();
        TaskPool e;
        MHF_CHECK(e.lanes() == helper_budget(1, cores) + 1);
    }

    return mhf::test::finish("psp_helper_pool");
}
