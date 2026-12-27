// Debugging (MHF_FLIP_TRACE=1): why a flip came late. What the game's thread and the drawing thread did is kept for a moment,
// and printed when the game's flip came more than half a blank late (the first 24 such flips, and 2 in time to compare with).
// MHF_FLIP_TRACE=even: instead, four flips in time one after the other, every 900: from the controller read ("g:pad") to the
// picture. One running game only.
#pragma once

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

namespace mhf::psp::gpu {

class FlipTrace {
public:
    static FlipTrace &get() {
        static FlipTrace trace;
        return trace;
    }
    [[nodiscard]] bool on() const { return on_; }
    void mark(const char *what, int value = 0) {
        if (!on_) return;
        std::lock_guard lock(mutex_);
        events_[next_++ % kSize] = {now_ms(), what, value};
    }
    // The game asks for its next picture to be shown.
    void flip() {
        if (!on_) return;
        std::lock_guard lock(mutex_);
        const double now = now_ms(), gap = now - last_;
        ++flips_;
        const bool even = even_ && flips_ % 900u >= 896u;
        const bool late = !even_ && gap > 42.0 && gap < 200.0, fine = flips_ > 900 && gap > 32.0 && gap < 35.0 && shown_fine_ < 2 && shown_late_ > 0;
        if (last_ > 0.0 && flips_ > 60 && ((late && shown_late_ < 24) || fine || even)) {
            ++(late ? shown_late_ : shown_fine_);
            std::fprintf(stderr, "[flip] %s: %.1f ms since the one before:", late ? "late" : "in time", gap);
            for (unsigned i = next_ > kSize ? next_ - kSize : 0; i < next_; ++i) {
                const Event &e = events_[i % kSize];
                if (e.at >= last_ - 8.0) std::fprintf(stderr, " %.1f %s%s", e.at - last_, e.what, e.value != 0 ? ("=" + std::to_string(e.value)).c_str() : "");
            }
            std::fprintf(stderr, "\n");
        }
        last_ = now;
        events_[next_++ % kSize] = {now, "FLIP", 0};
    }

private:
    struct Event {
        double at{};
        const char *what{""};
        int value{};
    };
    static constexpr unsigned kSize = 256;
    static double now_ms() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
    const bool on_ = std::getenv("MHF_FLIP_TRACE") != nullptr;
    const bool even_ = on_ && std::string(std::getenv("MHF_FLIP_TRACE")) == "even";
    std::mutex mutex_;
    std::array<Event, kSize> events_{};
    unsigned next_{}, flips_{}, shown_late_{}, shown_fine_{};
    double last_{};
};

} // namespace mhf::psp::gpu
