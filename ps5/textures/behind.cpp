// SPDX-License-Identifier: GPL-3.0-or-later
#include "behind.hpp"
#include "pace.hpp"

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

namespace mhf::ps5 {
using State = psp::textures::Making::State;
using Clock = std::chrono::steady_clock;

namespace {
} // namespace

SharpBehind::SharpBehind(SharpTextures &sharp, const ReadyGame &game, SharpStrength strength, std::function<void(SharpWish)> wish, std::function<void(const std::string &)> log)
    : sharp_(sharp), game_(game), wish_(std::move(wish)), log_(std::move(log)) {
    const ReadyGame::Sharp &one = game.sharp[static_cast<std::size_t>(strength)];
    making_.state = one.made ? State::done : State::not_made;
    making_.minutes_behind = strength == SharpStrength::soft ? 20 : 40;
    making_.minutes_before = sharp.minutes();
    making_.use_when_done = one.use;
    making_.start = [this] {
        making_.use_when_done = true; // asked for by someone who wants to see them
        wish_(SharpWish::behind);
        start();
    };
    making_.at_next_start = [this] {
        wish_(SharpWish::before);
        const std::lock_guard lock(mutex_);
        if (making_.state != State::running && making_.state != State::done) making_.state = State::next_start;
    };
    making_.stop = [this] {
        wish_(SharpWish::none);
        stop_ = true; // the thread says so when it has
    };
}

SharpBehind::~SharpBehind() {
    stop_ = true;
    const std::lock_guard lock(mutex_);
    end_thread();
}

void SharpBehind::end_thread() {
    if (std::exchange(running_, false)) pthread_join(thread_, nullptr);
}

void SharpBehind::start(int after_seconds) {
    const std::lock_guard lock(mutex_);
    if (making_.state == State::done) return;
    if (making_.state == State::running) { // stopped a moment ago, and not yet at the end: it goes on
        stop_ = false;
        if (making_.state == State::running) return;
    }
    end_thread(); // at its end already
    stop_ = false;
    after_ = after_seconds;
    making_.percent = 0;
    making_.minutes_left = 0;
    making_.state = State::running;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 4u << 20); // the console gives 64 KB to who does not ask
    running_ = pthread_create(&thread_, &attributes, [](void *self) -> void * { return static_cast<SharpBehind *>(self)->work(), nullptr; }, this) == 0;
    pthread_attr_destroy(&attributes);
    if (!running_) making_.state = State::failed;
}

void SharpBehind::work() {
    for (const auto until = Clock::now() + std::chrono::seconds(after_); !stop_ && Clock::now() < until;) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto since = Clock::now();
    double first = -1, mark = -1; // how much was done before, and at `marked`: the pace changes, so the last minutes count
    auto marked = since;
    Pace pace;
    const auto rest = [&] { return pace.rest(std::chrono::duration<double>(Clock::now() - since).count(), making_.pictures_late.load(std::memory_order_relaxed)); };
    psp::setup::Control control;
    control.stop = &stop_;
    control.report = [&](const psp::setup::SetupProgress &p) {
        if (p.total == 0 || p.done == 0) return;
        const double now = static_cast<double>(p.done) / static_cast<double>(p.total);
        if (first < 0) first = mark = now, marked = Clock::now();
        making_.percent = std::min(99, static_cast<int>(now * 100));
        const double seconds = std::chrono::duration<double>(Clock::now() - marked).count();
        if (now - first <= 0.02 || seconds < 20 || now <= mark) return;
        making_.minutes_left = std::max(1, static_cast<int>(seconds * (1 - now) / (now - mark) / 60 + 0.5));
        if (seconds > 120) mark = now, marked = Clock::now();
    };
    psp::setup::SetupError error;
    try {
        error = stop_ ? psp::setup::stopped_error() : sharp_.make(game_.image, game_.executable, game_.folder, control, rest);
    } catch (const std::exception &) { // the game goes on
        error = {psp::setup::SetupErrorCode::textures_failed, {}, {}};
    }
    log_("textures: behind the game: " + std::string(psp::setup::name_of(error.code)) + " after " + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - since).count()) + " s");
    if (!error || error.code == psp::setup::SetupErrorCode::textures_failed) wish_(SharpWish::none); // done, or it would fail again at every start
    making_.state.store(!error ? State::done : error.code == psp::setup::SetupErrorCode::stopped ? State::not_made : State::failed, std::memory_order_release);
}

} // namespace mhf::ps5
