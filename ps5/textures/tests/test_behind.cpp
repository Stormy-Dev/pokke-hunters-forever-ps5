// SPDX-License-Identifier: GPL-3.0-or-later
// SharpBehind with a stand-in for the network: started and stopped from the menu, gone on with, done, failed.
#include "behind.hpp"
#include "heat.hpp"
#include "pace.hpp"

#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

using namespace mhf::ps5;
using namespace std::chrono_literals;
using State = mhf::psp::textures::Making::State;
using mhf::psp::setup::SetupErrorCode;
using mhf::psp::setup::SetupStep;

static int failures = 0;
#define CHECK(x) \
    if (!(x)) std::printf("line %d: %s\n", __LINE__, #x), ++failures

struct Sharp final : SharpTextures {
    std::atomic<bool> waits{true};
    std::atomic<int> made{0};
    SetupErrorCode error = SetupErrorCode::none;
    float rest = 0;
    std::filesystem::path file(const std::filesystem::path &folder) const override { return folder / "x.zip"; }
    int minutes() const override { return 7; }
    std::uint64_t bytes() const override { return 1; }
    mhf::psp::setup::SetupError make(const std::filesystem::path &, const std::filesystem::path &, const std::filesystem::path &, const mhf::psp::setup::Control &control, const std::function<float()> &r) override {
        ++made;
        rest = r ? r() : 0.0f;
        control.tell(SetupStep::sharpen, 40, 100);
        while (waits && !control.stopped()) std::this_thread::sleep_for(1ms);
        if (control.stopped()) return mhf::psp::setup::stopped_error();
        return {error, {}, {}};
    }
};

static bool until(const auto &what) {
    for (int i = 0; i < 5000 && !what(); ++i) std::this_thread::sleep_for(1ms);
    return what();
}

int main() {
    {
        Heat heat; // breaks once the same work takes longer than it did, longer ones the slower it gets; none any more when it is quick again
        const auto work = [&](std::uint64_t microseconds) {
            float share = 0;
            for (int i = 0; i < Heat::kRuns; ++i) share = heat.rest(microseconds, 100'000);
            return share;
        };
        CHECK(work(66'000) == 0 && work(62'000) == 0 && work(75'000) == 0); // as it is on a console that is well
        for (int i = 0; i + 1 < Heat::kRuns; ++i) CHECK(heat.rest(i == 0 ? 200'000 : 62'000, 100'000) == 0); // one late run is not heat
        CHECK(heat.rest(62'000, 100'000) == 0);
        const float some = work(85'000), more = work(100'000);
        CHECK(some > 0 && more > some && work(1'000'000) == Heat::kMost && heat.slowest() > 10);
        CHECK(work(63'000) == 0 && heat.slower() < 1.1f);
    }
    Sharp sharp;
    ReadyGame game;
    std::vector<SharpWish> wishes;
    std::mutex mutex;
    const auto wish = [&](SharpWish w) { const std::lock_guard lock(mutex); wishes.push_back(w); };
    const auto last = [&] { const std::lock_guard lock(mutex); return wishes.empty() ? SharpWish::none : wishes.back(); };
    {
        SharpBehind behind(sharp, game, SharpStrength::detailed, wish, [](const std::string &) {});
        auto &m = behind.making();
        CHECK(m.state == State::not_made && m.minutes_before == 7 && m.minutes_behind > m.minutes_before);
        m.at_next_start();
        CHECK(m.state == State::next_start && last() == SharpWish::before && sharp.made == 0);
        m.start();
        m.start(); // another player, too
        CHECK(until([&] { return m.percent == 40; }) && m.state == State::running && last() == SharpWish::behind && sharp.made == 1 && sharp.rest > 0);
        m.stop();
        CHECK(until([&] { return m.state == State::not_made; }) && last() == SharpWish::none);
        sharp.error = SetupErrorCode::no_space;
        sharp.waits = false;
        m.start();
        CHECK(until([&] { return m.state == State::failed; }) && last() == SharpWish::behind); // the next start tries again
        sharp.error = SetupErrorCode::none;
        m.start();
        CHECK(until([&] { return m.state == State::done; }) && until([&] { return last() == SharpWish::none; }) && sharp.made == 3);
        m.start();
        m.at_next_start();
        CHECK(m.state == State::done && sharp.made == 3);
        sharp.waits = true;
    }
    {
        SharpBehind behind(sharp, game, SharpStrength::detailed, wish, [](const std::string &) {});
        behind.start();
        CHECK(until([&] { return sharp.made == 4; }));
    } // the game ends in the middle: it waits for the thread
    game.sharp[0].made = true;
    CHECK(SharpBehind(sharp, game, SharpStrength::detailed, wish, [](const std::string &) {}).making().state == State::done);
    { // no picture late: faster and faster, to a limit. Some late twice running: slower, and what was too fast waits a minute
        Pace pace;
        double t = 0;
        std::uint32_t late = 0;
        const auto look = [&](std::uint32_t more) { late += more; t += 3.1; return pace.rest(t, late); };
        CHECK(pace.rest(t, late) == Pace::kFirst);
        for (int i = 0; i < 40; ++i) look(0);
        const float least = look(0);
        CHECK(least == Pace::kLeast);
        CHECK(look(1) == least); // one now and then is no reason
        CHECK(look(9) == least && look(0) == least); // an area that opened: once
        look(5);
        const float slower = look(5);
        CHECK(slower > least);
        for (int i = 0; i < 12; ++i) CHECK(look(0) > least);
        for (int i = 0; i < 40; ++i) look(0);
        CHECK(look(0) == least);
        for (int i = 0; i < 40; ++i) look(9);
        CHECK(look(9) == Pace::kMost);
    }
    std::printf("sharp_behind: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
