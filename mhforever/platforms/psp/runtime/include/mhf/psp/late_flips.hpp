// Debugging (MHF_LATE_FLIPS=1): what each of the game's pictures that came late was busy with. Unlike MHF_FLIP_TRACE it takes
// any number of games running at once: each has its own ring, filled by its own two threads without a lock, and a late picture's
// line is printed two seconds after it, so that the printing does not make the next one late. MHF_LATE_FLIPS=<ms>: late from
// that gap on (1: 40 ms); a gap of 0.1 prints every picture, to measure the steps on a computer too slow to be in time.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

namespace mhf::psp::gpu {

class LateFlips {
public:
    using Clock = std::chrono::steady_clock;
    // The first are the game's thread's, the others the drawing thread's. Some lie within others (the lists hold all the drawing).
    enum Step { kDisc, kOverlay, kInterpreted, kDrawWait, kLists, kVertices, kAssembled, kShadowPlan, kShadowSetup, kShadowMaps, kTextures,
                kTextureChecks, kTextureLooks, kPackLookups, kHdText, kPackTextures, kPipelines, kMemory, kWaitGpu, kAcquire,
                kQueueLock, kSubmit, kPresent, kReadback, kBetween, kSteps };
    static constexpr int kFirstDrawing = kLists;

    [[nodiscard]] static double limit_ms() {
        static const double limit = [] {
            const char *v = std::getenv("MHF_LATE_FLIPS");
            const double ms = v != nullptr ? std::atof(v) : 0.0;
            return ms == 1.0 ? 40.0 : ms;
        }();
        return limit;
    }
    [[nodiscard]] static bool on() { return limit_ms() > 0.0; }

    // Counts the time while alive to the calling thread's step.
    class Scope {
    public:
        explicit Scope(Step step) : step_(step), on_(LateFlips::on()) {
            if (on_) from_ = Clock::now();
        }
        ~Scope() {
            if (on_) add(step_, Clock::now() - from_);
        }
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

    private:
        Step step_;
        bool on_;
        Clock::time_point from_{};
    };
    static void add(Step step, Clock::duration took) {
        spent().ms[step] += std::chrono::duration<float, std::milli>(took).count();
        ++spent().count[step];
    }
    static void count(Step step) {
        if (on()) ++spent().count[step];
    }

    // The game's thread: the screen shows nothing of the game (a zone loads), or how much a fade covers (255: all of it).
    static void screen(bool covered, int fade) {
        if (!on()) return;
        Screen &s = seen();
        if (covered != s.covered) (covered ? s.from : s.until) = Clock::now();
        s.covered = covered;
        s.fade = fade;
    }

    // The game's thread: the test autopilot turns this player's view (from 0) now, so that [late] and [pictures] can tell it.
    static void turning(int player, bool now) {
        seen().turning = now;
        if (player >= 0 && player < kPlayers) views_turning()[static_cast<std::size_t>(player)].store(now, std::memory_order_relaxed);
    }
    [[nodiscard]] static bool turning(std::size_t player) {
        return player < views_turning().size() && views_turning()[player].load(std::memory_order_relaxed);
    }

    // The game's thread, at its flip: the run's time, its CPU time so far, the longest wait of one of its guest threads since the last
    // flip, and what the guest thread that flips waited for.
    void flip(const std::string &tag, std::uint64_t now_us, std::uint64_t cpu_us, const char *wait, const std::string &object, std::uint64_t wait_us,
              std::string waited = {}) {
        Flip &f = flips_[flipped_ % kSize];
        const Screen &s = seen();
        const auto now = Clock::now();
        f.at = static_cast<double>(now_us) / 1e6;
        f.gap = static_cast<float>(now_us - last_us_) / 1000.0f;
        f.cpu = static_cast<float>(cpu_us - last_cpu_) / 1000.0f;
        f.spent = std::exchange(spent(), Spent{});
        f.covered = s.covered;
        f.fade = s.fade;
        f.turning = s.turning;
        f.since = s.until != Clock::time_point{} ? std::chrono::duration<float>(now - s.until).count() : -1.0f;
        f.wait = wait;
        f.wait_ms = static_cast<float>(wait_us) / 1000.0f;
        f.object.fill('\0');
        std::copy_n(object.begin(), std::min(object.size(), f.object.size() - 1u), f.object.begin());
        f.waited = std::move(waited);
        last_us_ = now_us;
        last_cpu_ = cpu_us;
        ++flipped_;
        if (flipped_ > kLater + 1u) print(tag, flipped_ - 1u - kLater);
    }

    // The drawing thread, as it comes to the picture of a flip (as many as flips, in their order): its CPU time so far.
    void present(std::uint64_t cpu_us) {
        const std::uint64_t n = presented_.load(std::memory_order_relaxed);
        Drawn &d = drawn_[n % kSize];
        const auto now = Clock::now();
        d.gap = n != 0 ? std::chrono::duration<float, std::milli>(now - last_present_).count() : 0.0f;
        d.cpu = static_cast<float>(cpu_us - last_drawing_cpu_) / 1000.0f;
        d.spent = std::exchange(spent(), Spent{});
        last_present_ = now;
        last_drawing_cpu_ = cpu_us;
        presented_.store(n + 1u, std::memory_order_release);
    }

private:
    static constexpr std::size_t kSize = 256; // pictures kept: the drawing thread is never this far behind the game's
    static constexpr std::uint64_t kLater = 60;
    static constexpr int kPlayers = 4;
    static constexpr std::array<const char *, kSteps> kNames{"disc", "overlay", "interpreted", "waiting for the drawing", "lists", "vertices",
                                                             "assembled and drawn", "shadow plan", "shadow setup", "shadow maps", "textures",
                                                             "texture checks", "texture looks", "pack lookups", "HD text", "pack textures",
                                                             "pipelines", "new memory", "wait gpu", "acquire", "queue lock", "submit",
                                                             "present", "readback", "in-between"};
    struct Spent {
        std::array<float, kSteps> ms{};
        std::array<std::uint32_t, kSteps> count{};
    };
    struct Screen {
        bool covered{}, turning{};
        int fade{};
        Clock::time_point from{}, until{};
    };
    struct Flip {
        double at{};
        float gap{}, cpu{}, since{}, wait_ms{};
        Spent spent;
        bool covered{}, turning{};
        int fade{};
        const char *wait{""};
        std::array<char, 24> object{};
        std::string waited; // the flipping thread's own waits (Kernel::take_waited)
    };
    struct Drawn {
        float gap{}, cpu{};
        Spent spent;
    };
    static std::array<std::atomic<bool>, kPlayers> &views_turning() {
        static std::array<std::atomic<bool>, kPlayers> views{};
        return views;
    }
    static Spent &spent() {
        static thread_local Spent mine;
        return mine;
    }
    static Screen &seen() {
        static thread_local Screen mine;
        return mine;
    }
    static void steps(std::string &line, const Spent &s, int first, int end) {
        char part[64];
        for (int i = first; i < end; ++i) {
            const auto at = static_cast<std::size_t>(i);
            if (s.count[at] == 0) continue;
            std::snprintf(part, sizeof part, ", %s %.1f (%u)", kNames[at], static_cast<double>(s.ms[at]), s.count[at]);
            line += part;
        }
    }
    void print(const std::string &tag, std::uint64_t n) const {
        const Flip &f = flips_[n % kSize];
        const bool drawn = presented_.load(std::memory_order_acquire) > n;
        const Drawn &d = drawn_[n % kSize];
        const double limit = limit_ms();
        if (static_cast<double>(f.gap) < limit && (!drawn || static_cast<double>(d.gap) < limit)) return;
        char part[160];
        std::snprintf(part, sizeof part, "[late]%s%s t=%.3f s, gap %.1f ms", tag.empty() ? "" : " ", tag.c_str(), f.at, static_cast<double>(f.gap));
        std::string line = part;
        if (f.covered) line += ", covered";
        else if (f.since >= 0.0f) {
            std::snprintf(part, sizeof part, ", %.2f s after a cover, fade %d", static_cast<double>(f.since), f.fade);
            line += part;
        }
        if (f.turning) line += ", turning";
        std::snprintf(part, sizeof part, "; game: cpu %.1f, longest wait %.1f (%s '%s')", static_cast<double>(f.cpu), static_cast<double>(f.wait_ms), f.wait,
                      f.object.data());
        line += part;
        steps(line, f.spent, 0, kFirstDrawing);
        if (!f.waited.empty()) line += "; its thread waited: " + f.waited;
        if (drawn) {
            std::snprintf(part, sizeof part, "; drawing: gap %.1f, cpu %.1f", static_cast<double>(d.gap), static_cast<double>(d.cpu));
            line += part;
            steps(line, d.spent, kFirstDrawing, kSteps);
        }
        std::fprintf(stderr, "%s\n", line.c_str());
    }

    std::array<Flip, kSize> flips_{};
    std::array<Drawn, kSize> drawn_{};
    // The game's thread only.
    std::uint64_t flipped_{}, last_us_{}, last_cpu_{};
    // The drawing thread only, but for `presented_`.
    std::atomic<std::uint64_t> presented_{};
    Clock::time_point last_present_{};
    std::uint64_t last_drawing_cpu_{};
};

} // namespace mhf::psp::gpu
