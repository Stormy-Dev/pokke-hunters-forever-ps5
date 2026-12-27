// SPDX-License-Identifier: GPL-3.0-or-later
#include "frame_pump.hpp"

#include <cstring>
#include <utility>

namespace mhf::ps5 {

FramePump::FramePump(Show show) : show_(std::move(show)), thread_([this] { run(); }) {}

FramePump::~FramePump() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

void FramePump::submit(const std::uint32_t *pixels, int width, int height, int stride) {
    if (width <= 0 || height <= 0) return;
    {
        std::lock_guard lock(mutex_);
        ++stats_.submitted;
        if (stats_.stopped) return;
        if (has_pending_) ++stats_.skipped; // the previous one was never shown
        pending_.resize(static_cast<std::size_t>(width) * height);
        for (int y = 0; y < height; ++y)
            std::memcpy(pending_.data() + static_cast<std::size_t>(y) * width, pixels + static_cast<std::size_t>(y) * stride,
                        static_cast<std::size_t>(width) * 4);
        pending_w_ = width;
        pending_h_ = height;
        has_pending_ = true;
    }
    wake_.notify_one();
}

void FramePump::run() {
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return quit_ || has_pending_; });
        if (quit_) return;
        std::swap(pending_, showing_);
        const int w = pending_w_, h = pending_h_;
        has_pending_ = false;
        busy_ = true;
        lock.unlock();
        const bool ok = show_(showing_.data(), w, h);
        lock.lock();
        busy_ = false;
        ++stats_.shown;
        if (!ok) stats_.stopped = true;
        idle_.notify_all();
    }
}

FramePump::Stats FramePump::stats() const {
    std::lock_guard lock(mutex_);
    return stats_;
}

void FramePump::drain() {
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [this] { return (!has_pending_ && !busy_) || stats_.stopped; });
}

} // namespace mhf::ps5
