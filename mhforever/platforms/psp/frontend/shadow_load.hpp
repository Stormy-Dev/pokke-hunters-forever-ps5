#pragma once

// Whether two players' shadows, normally worked out at their pictures' full size, go down to half of it each way because
// the GPU has no time left (vk_backend.cpp). They go first, then the pictures (interpolation::LateFlips). The players share
// one GPU: one decision for both views, from what all their frames keep it busy. Pure: no Vulkan, times come in.
//
// Down: the GPU busy nearly all of the time for half a second, or flips coming late with the GPU to blame. Back: only when the
// full size would fit with room to spare. What it would take on top is known from before; the pictures that are left out
// count as if they were drawn. Best seen by nobody: right after a zone has loaded for all the views; elsewhere only after a
// long calm, longer each time it was too early.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <vector>

namespace mhf::psp {

class ShadowLoad {
public:
    static constexpr double kWindow = 250.0;      // ms of the GPU's time looked at together
    static constexpr double kLag = 60.0;          // a frame's times are read a few frames late, each view's at another moment
    static constexpr double kFull = 0.90;         // busy for this share: about to be late
    static constexpr double kFits = 0.80;         // what the full size may take to come back
    static constexpr double kToBlame = 0.80;      // busy at least this much: late flips may be the GPU's
    static constexpr int kSure = 2;               // windows in a row
    static constexpr int kCalm = 80, kLongestCalm = 640; // windows that fit before it comes back amid the game
    static constexpr int kAfterPause = 8;         // windows after a loading screen in which it may come back at once
    static constexpr int kSoon = 240;             // down again within so many windows: it had come back too early
    static constexpr double kLongest = 1000.0;    // ms: a frame that seems to take longer was not measured right
    static constexpr double kSaved = 2.0;         // ms a picture that half the size saves at 1920x1088 (PS5, 2026-12-27)

    // At each flip of a view whose shadows are at full size unless this says otherwise. `rate`: the pictures a second it would
    // show with a GPU fast enough; `pixels`: of a picture; `early`: go down before pictures are late (a console, whose
    // clock is steady: a PC's GPU that clocks down to save power looks as busy); `halved`: pictures are left out for late flips.
    void view(const void *who, double rate, double pixels, bool early, bool halved) {
        const std::lock_guard lock(mutex_);
        View *v = find(who);
        if (v == nullptr) v = &views_.emplace_back();
        *v = {who, rate, kSaved * pixels / (1920.0 * 1088.0), early, halved, v->after_pause};
    }
    // The view is gone, or its shadows no longer at full size (one player, or three; another resolution; no shadows).
    void leave(const void *who) {
        const std::lock_guard lock(mutex_);
        std::erase_if(views_, [&](const View &v) { return v.who == who; });
        if (!views_.empty()) return;
        half_ = false;
        frames_.clear();
        busy_ = per_picture_ = 0.0;
        over_ = fits_ = settling_ = 0;
        since_back_ = kSoon;
        calm_ = kCalm;
    }
    // A frame the GPU has done, of any view, by its own clock in ms; `picture`: it showed one.
    void frame(double begin, double end, bool picture) {
        const std::lock_guard lock(mutex_);
        if (views_.empty() || !(end >= begin && end - begin <= kLongest)) return;
        // Nothing for long, or the clock started again: a new start.
        if (frames_.empty() || end < start_ - 1000.0 || begin > newest_ + 1000.0) {
            frames_.clear();
            start_ = begin;
            newest_ = end;
        }
        frames_.push_back({begin, end, picture});
        newest_ = std::max(newest_, end);
        while (newest_ >= start_ + kWindow + kLag) look();
    }
    // This view's zone was loading, or a menu covered it. Once that is so of all the views, a change is not seen, and what
    // comes is another scene; one player's menu does not change the other's shadows.
    void pause(const void *who) {
        const std::lock_guard lock(mutex_);
        View *v = find(who);
        if (v == nullptr) return;
        v->after_pause = kAfterPause;
        if (all_paused()) fits_ = over_ = 0;
    }
    // Flips come late. True: the shadows give way (now, or they just did), so the pictures need not.
    bool late() {
        const std::lock_guard lock(mutex_);
        if (half_) return settling_ > 0;
        if (views_.empty() || busy_ < kToBlame) return false;
        down("flips are late");
        return true;
    }
    [[nodiscard]] bool half() const { return half_.load(std::memory_order_relaxed); }

private:
    struct View {
        const void *who{};
        double rate{}, saved{};
        bool early{}, halved{};
        int after_pause{}; // windows left in which its pause counts
    };
    struct Frame {
        double begin{}, end{};
        bool picture{};
    };
    View *find(const void *who) {
        const auto v = std::find_if(views_.begin(), views_.end(), [&](const View &x) { return x.who == who; });
        return v != views_.end() ? &*v : nullptr;
    }

    [[nodiscard]] bool all_paused() const {
        return std::all_of(views_.begin(), views_.end(), [](const View &v) { return v.after_pause > 0; });
    }

    // One window: how long any frame kept the GPU busy (they overlap), and what that means.
    void look() {
        const double from = start_, to = start_ + kWindow;
        std::sort(frames_.begin(), frames_.end(), [](const Frame &a, const Frame &b) { return a.begin < b.begin; });
        double busy = 0.0, reached = from;
        int pictures = 0;
        for (const Frame &f : frames_) {
            const double a = std::max(f.begin, reached), b = std::min(f.end, to);
            if (b > a) busy += b - a, reached = b;
            if (f.picture && f.end >= from && f.end < to) ++pictures;
        }
        std::erase_if(frames_, [&](const Frame &f) { return f.end < to; });
        start_ = to;
        busy_ = busy / kWindow;
        double rate = 0.0, saved = 0.0;
        bool early = false, halved = false;
        for (const View &v : views_) {
            rate += v.rate;
            saved = std::max(saved, v.saved);
            early = early || v.early;
            halved = halved || v.halved;
        }
        since_back_ = std::min(since_back_ + 1, kSoon);
        const bool loaded = all_paused();
        const bool settled = settling_ > 0 && --settling_ == 0; // also with few pictures: a GPU too slow at half size as well
        // A menu, a loading screen: too few pictures to tell what one takes.
        if (pictures == 0 || pictures < 0.4 * rate * kWindow / 1000.0) {
            over_ = 0;
            return;
        }
        for (View &v : views_) v.after_pause = std::max(v.after_pause - 1, 0);
        const double each = busy / pictures;
        const double wanted = each * rate / 1000.0; // busy with every picture drawn
        if (!half_) {
            per_picture_ = each;
            over_ = (early && busy_ >= kFull) || (halved && wanted >= kFull) ? over_ + 1 : 0;
            if (over_ >= kSure) down(halved ? "pictures are left out" : "no time left");
            return;
        }
        if (settled) saved_ = std::clamp(per_picture_ - each, 0.0, 3.0 * saved); // what it saved here, if that is more
        if (settled || settling_ > 0) return; // frames of before are in it
        const bool fits = (each + std::max(saved, saved_)) * rate / 1000.0 <= kFits;
        fits_ = fits ? fits_ + 1 : 0;
        if (fits_ < (loaded ? kSure : calm_)) return;
        std::fprintf(stderr, "[vulkan] shadows at full size again: gpu busy %.0f%%, %.2f ms a picture%s\n", busy_ * 100.0, each,
                     loaded ? " (a zone was loaded)" : "");
        half_ = false;
        over_ = since_back_ = 0;
    }

    void down(const char *why) {
        calm_ = since_back_ < kSoon ? std::min(calm_ * 2, kLongestCalm) : kCalm;
        std::fprintf(stderr, "[vulkan] shadows at half size, %s: gpu busy %.0f%%, %.2f ms a picture\n", why, busy_ * 100.0, per_picture_);
        half_ = true;
        settling_ = 2;
        saved_ = 0.0;
        over_ = fits_ = 0;
        for (View &v : views_) v.after_pause = 0;
    }

    std::mutex mutex_; // each view draws on a thread of its own
    std::vector<View> views_;
    std::vector<Frame> frames_; // not looked at yet, or reaching into the next window
    double start_{}, newest_{}; // the window's start, the latest end
    double busy_{}, per_picture_{}; // the last window's share; ms a picture at full size
    double saved_{};                // ms a picture, measured when it went down
    int over_{}, fits_{};           // windows in a row
    int settling_{};                // windows until its going down shows
    int since_back_{kSoon}, calm_{kCalm};
    std::atomic<bool> half_{false};
};

} // namespace mhf::psp
