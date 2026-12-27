#pragma once

// The pictures one renderer hands to the compositor in split screen (vk::ViewTarget): a ring of three, each free, being
// drawn, the latest, or held by a compositor frame until the GPU has read it. The renderer (one thread) takes a slot that
// is neither the latest nor held, draws into it and publishes it after its submit; the compositor latches the latest
// and releases it once its own submit reading it is done. No Vulkan here: the state machine alone, tested on its own.
//
// Three slots are enough while the compositor holds at most one slot per renderer at a time (it releases the last
// frame's before it latches the next): one latest, one held, one to draw into.

#include <array>
#include <cstdint>
#include <mutex>

namespace mhf::psp {

class PictureSlots {
public:
    static constexpr int kSlots = 3;

    struct Latched {
        int slot = -1; // -1: nothing published yet
        std::uint64_t serial = 0; // 1 for the first picture published, then one more for each
    };

    // ---- the renderer
    // A slot to draw into: never the latest nor a held one. The slot it took last without publishing (a failed submit) is
    // taken again. -1 when there is none (the compositor holds more than it should): show nothing this time.
    int acquire() {
        std::lock_guard lock(mutex_);
        if (drawing_ >= 0 && drawing_ != latest_ && holds_[static_cast<std::size_t>(drawing_)] == 0) return drawing_;
        for (int i = 0; i < kSlots; ++i) {
            const int slot = (next_ + i) % kSlots;
            if (slot == latest_ || holds_[static_cast<std::size_t>(slot)] != 0) continue;
            drawing_ = slot;
            next_ = (slot + 1) % kSlots;
            return slot;
        }
        return -1;
    }
    // `slot` (from acquire) is drawn: its submit was made. It becomes the latest picture.
    void publish(int slot) {
        std::lock_guard lock(mutex_);
        if (slot < 0 || slot >= kSlots) return;
        latest_ = slot;
        ++serial_;
        if (drawing_ == slot) drawing_ = -1;
    }

    // ---- the compositor
    // Holds the latest picture until release(); a slot may be held more than once.
    Latched latch() {
        std::lock_guard lock(mutex_);
        if (latest_ < 0) return {};
        ++holds_[static_cast<std::size_t>(latest_)];
        return {latest_, serial_};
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
    mutable std::mutex mutex_;
    int latest_ = -1, drawing_ = -1, next_ = 0;
    std::uint64_t serial_ = 0;
    std::array<int, kSlots> holds_{};
};

} // namespace mhf::psp
