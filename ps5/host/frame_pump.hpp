#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
// Hands pictures from the emulation thread to a display thread, so the emulation never waits for the display: submit()
// copies the picture and returns at once; the thread shows the newest picture (one that is replaced before it was shown
// is skipped and counted). The display's own pacing (FIFO: one picture per refresh) stays on the display thread.
// Pure, so it is tested on the PC.

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace mhf::ps5 {

class FramePump {
public:
    // `show` runs on the pump's thread for every picture (width*height pixels, tightly packed); false stops the pump.
    using Show = std::function<bool(const std::uint32_t *pixels, int width, int height)>;
    explicit FramePump(Show show);
    ~FramePump();
    FramePump(const FramePump &) = delete;
    FramePump &operator=(const FramePump &) = delete;

    void submit(const std::uint32_t *pixels, int width, int height, int stride);

    struct Stats {
        std::uint64_t submitted{}, shown{}, skipped{};
        bool stopped{};
    };
    [[nodiscard]] Stats stats() const;
    // Waits until every submitted picture was shown or skipped (tests).
    void drain();

private:
    void run();

    Show show_;
    mutable std::mutex mutex_;
    std::condition_variable wake_, idle_;
    std::vector<std::uint32_t> pending_, showing_;
    int pending_w_{}, pending_h_{};
    bool has_pending_{}, busy_{}, quit_{};
    Stats stats_;
    std::thread thread_;
};

} // namespace mhf::ps5
