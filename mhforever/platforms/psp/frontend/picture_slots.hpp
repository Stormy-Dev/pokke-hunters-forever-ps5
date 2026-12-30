#pragma once

// The pictures one renderer hands to the compositor in split screen (vk::ViewTarget): a ring of four, each free, being
// drawn, the latest, or held by a compositor frame until the GPU has read it. The renderer (one thread) takes a slot that
// is neither the latest nor held, draws into it and publishes it after its submit; the compositor latches the latest
// and releases it once its own submit reading it is done. No Vulkan here: the state machine alone, tested on its own.
//
// The compositor holds at most one slot per renderer at a time (it releases the last frame's before it latches the next):
// one held, the latest, the one before it that waits for its turn, one to draw into.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <utility>

namespace mhf::psp {

// What the display really got of one renderer's pictures: a rate of pictures made says nothing of one shown twice or of one
// that never showed. The compositor counts each picture it takes.
struct PictureCount {
    std::uint64_t serial{};                  // the last one taken
    std::uint32_t taken{}, again{}, left_out{}; // times one was taken; the same as before; never shown
    double waited_ms{}, longest_ms{};        // from its publishing until it was first taken
    std::uint32_t turning{}, turning_again{}, turning_left_out{}; // of these, while a test turned the view (MHF_LOOK)

    // How many of the display's pictures each of the last three stayed (a game at half the display's rate: two each).
    std::uint32_t stays{};
    std::array<std::uint32_t, 3> stayed{};

    // Whether a picture came late: the one before it stayed longer than the last three did.
    bool take(std::uint64_t next, double ms, bool turns = false) {
        if (next == 0) return false; // nothing published yet
        ++taken;
        turning += turns ? 1u : 0u;
        if (next == serial) {
            ++again;
            turning_again += turns ? 1u : 0u;
            ++stays;
            return false;
        }
        const bool late = serial != 0 && stayed[0] != 0 && stays > std::max({stayed[0], stayed[1], stayed[2]});
        if (serial != 0) stayed = {stayed[1], stayed[2], stays};
        stays = 1;
        if (serial != 0 && next > serial) {
            const auto missed = static_cast<std::uint32_t>(next - serial - 1u);
            left_out += missed;
            turning_left_out += turns ? missed : 0u;
        }
        serial = next;
        waited_ms += ms;
        longest_ms = std::max(longest_ms, ms);
        return late;
    }
    [[nodiscard]] std::uint32_t different() const { return taken - again; }
    void restart() { const PictureCount old = *this; *this = PictureCount{}; serial = old.serial, stays = old.stays, stayed = old.stayed; } // counts anew, the last one stays known
};

// Which of the published pictures the compositor takes.
enum class PictureOrder {
    Newest,      // the last one published
    AtTheirTime, // the last one whose moment has come: each is held until it is as late as the slowest of late
    InTurn,      // of those, the one after the last taken: none twice and none left out while they come at the display's rate
};

class PictureSlots {
public:
    using Clock = std::chrono::steady_clock;
    // A picture is held no longer than this after the moment it was meant for.
    static constexpr Clock::duration kMostHeld = std::chrono::milliseconds(4);
    // In turn, a picture that waited this many of the compositor's in a row (two seconds at 120) waits for nothing.
    static constexpr int kWaitedLong = 240;
    static constexpr int kSlots = 4;

    struct Latched {
        int slot = -1; // -1: nothing published yet
        std::uint64_t serial = 0; // 1 for the first picture published, then one more for each
        Clock::time_point published{};
    };

    // ---- the renderer
    // A slot to draw into: never the latest nor a held one. The slot it took last without publishing (a failed submit) is
    // taken again. -1 when there is none (the compositor holds more than it should): show nothing this time.
    int acquire() {
        std::lock_guard lock(mutex_);
        if (drawing_ >= 0 && drawing_ != latest_ && holds_[static_cast<std::size_t>(drawing_)] == 0) return drawing_;
        int oldest = -1; // the one before the latest may still wait for its turn
        for (int slot = 0; slot < kSlots; ++slot) {
            const auto s = static_cast<std::size_t>(slot);
            if (slot == latest_ || holds_[s] != 0) continue;
            if (oldest < 0 || serials_[s] < serials_[static_cast<std::size_t>(oldest)]) oldest = slot;
        }
        if (oldest >= 0) serials_[static_cast<std::size_t>(oldest)] = 0;
        return drawing_ = oldest;
    }
    // `slot` (from acquire) is drawn: its submit was made. It becomes the latest picture.
    // `meant`: the moment it was meant to show, where it has one. The pictures between two flips take time to draw and the
    // flip's own takes none, so published as they were done they came unevenly.
    void publish(int slot, Clock::time_point now = Clock::now(), Clock::time_point meant = {}) {
        std::lock_guard lock(mutex_);
        if (slot < 0 || slot >= kSlots) return;
        latest_ = slot;
        ++serial_;
        published_[static_cast<std::size_t>(slot)] = now;
        serials_[static_cast<std::size_t>(slot)] = serial_;
        from_[static_cast<std::size_t>(slot)] = meant != Clock::time_point{} ? std::max(now, meant + held_until(now - meant)) : now;
        if (drawing_ == slot) drawing_ = -1;
    }

    // ---- the compositor
    // Holds the latest picture until release(); a slot may be held more than once.
    Latched latch() {
        std::lock_guard lock(mutex_);
        return hold(latest_);
    }
    // The compositor's picture for `now`; never one from before the last it took here.
    Latched latch(PictureOrder order, Clock::time_point now) {
        std::lock_guard lock(mutex_);
        int slot = order == PictureOrder::Newest ? latest_ : due(now);
        if (order == PictureOrder::InTurn) slot = in_turn(slot);
        if (slot >= 0) taken_ = serials_[static_cast<std::size_t>(slot)];
        return hold(slot);
    }
    void release(int slot) {
        std::lock_guard lock(mutex_);
        if (slot < 0 || slot >= kSlots || holds_[static_cast<std::size_t>(slot)] == 0) return;
        --holds_[static_cast<std::size_t>(slot)];
    }
    // How many pictures were published (0: none yet).
    [[nodiscard]] std::uint64_t serial() const {
        std::lock_guard lock(mutex_);
        return serial_;
    }

private:
    Latched hold(int slot) {
        if (slot < 0) return {};
        const auto s = static_cast<std::size_t>(slot);
        ++holds_[s];
        return {slot, serials_[s], published_[s]};
    }
    // The newest whose moment has come, else the one shown last, else (that one is drawn over) the next there is.
    [[nodiscard]] int due(Clock::time_point now) const {
        int newest = -1, next = -1;
        for (int i = 0; i < kSlots; ++i) {
            const auto s = static_cast<std::size_t>(i);
            if (serials_[s] == 0 || serials_[s] < taken_) continue;
            if ((from_[s] <= now || serials_[s] == taken_) && (newest < 0 || serials_[s] > serials_[static_cast<std::size_t>(newest)])) newest = i;
            if (next < 0 || serials_[s] < serials_[static_cast<std::size_t>(next)]) next = i;
        }
        return newest >= 0 ? newest : next;
    }
    // The one after the last taken, where `newest` is the last whose moment has come. A renderer and the display at one rate
    // but not in step: which picture was the newest at each of the display's moments hung on tenths of a millisecond, so one
    // showed twice and the next never. Taken in turn, the first time one is missing makes the next wait for a turn, and from
    // then on there is always one. Never more than one waits (after a gap the pictures that came at once are left out), and
    // not for good: one that was never needed goes.
    int in_turn(int newest) {
        if (newest < 0) return newest;
        const std::uint64_t last = serials_[static_cast<std::size_t>(newest)];
        if (taken_ == 0 || last <= taken_) {
            waiting_ = 0;
            return newest;
        }
        std::uint64_t turn = std::max(taken_ + 1u, last - 1u);
        if (turn < last && waiting_ >= kWaitedLong) turn = last;
        for (int i = 0; i < kSlots; ++i) {
            if (serials_[static_cast<std::size_t>(i)] != turn) continue;
            waiting_ = turn < last ? waiting_ + 1 : 0;
            return i;
        }
        waiting_ = 0;
        return newest; // drawn over
    }
    // How long after its moment a picture shows: as late as the slowest of the last one to two seconds' (at 120 a second).
    // One later than kMostHeld had a list or a hitch before it: it shows at once and does not hold the others.
    Clock::duration held_until(Clock::duration late) {
        if (late > slowest_ && late <= kMostHeld) slowest_ = late;
        const Clock::duration held = std::max(slowest_, slowest_before_);
        if (++since_ >= 128) {
            since_ = 0;
            slowest_before_ = std::exchange(slowest_, Clock::duration{});
        }
        return held;
    }

    mutable std::mutex mutex_;
    int latest_ = -1, drawing_ = -1;
    std::uint64_t serial_ = 0;
    std::array<int, kSlots> holds_{};
    std::array<Clock::time_point, kSlots> published_{}, from_{}; // when each was, and from when on it shows
    std::array<std::uint64_t, kSlots> serials_{}; // 0: no whole picture in it
    std::uint64_t taken_ = 0; // the last picture the compositor took
    Clock::duration slowest_{}, slowest_before_{};
    int since_ = 0, waiting_ = 0;
};

} // namespace mhf::psp
