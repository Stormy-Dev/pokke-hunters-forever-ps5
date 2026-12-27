// Split screen without Vulkan: where each player's picture goes in the window (split_layout.hpp), and the three slots a
// renderer hands its pictures to the compositor through (picture_slots.hpp), alone and with a renderer and a compositor
// on threads of their own. The slots' pixels are plain values: a slot drawn into while held would be a data race,
// which ThreadSanitizer reports, and a wrong picture, which the checks report.

#include "picture_slots.hpp"
#include "split_layout.hpp"

#include "check.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

using mhf::psp::PictureSlots;
using mhf::psp::ViewRect;

void layouts() {
    using mhf::psp::split_layout;
    MHF_CHECK(split_layout(1, 1920, 1080) == (std::vector<ViewRect>{{0, 0, 1920, 1080}}));
    MHF_CHECK(split_layout(2, 1920, 1080) == (std::vector<ViewRect>{{0, 0, 1920, 540}, {0, 540, 1920, 540}}));
    MHF_CHECK(split_layout(2, 1920, 1080, true) == (std::vector<ViewRect>{{0, 0, 960, 1080}, {960, 0, 960, 1080}}));
    MHF_CHECK(split_layout(3, 3840, 2160) ==
              (std::vector<ViewRect>{{0, 0, 1920, 1080}, {1920, 0, 1920, 1080}, {0, 1080, 1920, 1080}}));
    MHF_CHECK(mhf::psp::split_status_panel(3, 3840, 2160) == (ViewRect{1920, 1080, 1920, 1080}));
    MHF_CHECK(mhf::psp::split_status_panel(4, 3840, 2160) == ViewRect{});
    MHF_CHECK(split_layout(4, 3840, 2160).size() == 4u);
    // Odd sizes: no gaps, no overlap, the extra pixel to the right and bottom.
    const auto odd = split_layout(4, 1921, 1081);
    MHF_CHECK(odd[0] == (ViewRect{0, 0, 960, 540}));
    MHF_CHECK(odd[3] == (ViewRect{960, 540, 961, 541}));
    const auto stacked = split_layout(2, 7, 5);
    MHF_CHECK(stacked[0].height + stacked[1].height == 5 && stacked[1].y == stacked[0].height);
    // Out of range: clamped, never empty.
    MHF_CHECK(split_layout(0, 100, 100).size() == 1u);
    MHF_CHECK(split_layout(9, 100, 100).size() == 4u);
    MHF_CHECK(split_layout(1, -5, 10)[0] == (ViewRect{0, 0, 0, 10}));
    // The border inset, never below 1x1.
    MHF_CHECK(mhf::psp::inset({10, 20, 100, 50}, 2) == (ViewRect{12, 22, 96, 46}));
    MHF_CHECK(mhf::psp::inset({0, 0, 3, 3}, 5) == (ViewRect{1, 1, 1, 1}));
    MHF_CHECK(mhf::psp::inset({0, 0, 1, 1}, 5) == (ViewRect{0, 0, 1, 1}));
}

void slots_alone() {
    PictureSlots s;
    MHF_CHECK(s.latch().slot == -1 && s.serial() == 0); // nothing published yet
    const int a = s.acquire();
    MHF_CHECK(a >= 0);
    MHF_CHECK(s.acquire() == a); // not published (a failed submit): the same slot again
    s.publish(a);
    MHF_CHECK(s.serial() == 1);
    const PictureSlots::Latched held = s.latch();
    MHF_CHECK(held.slot == a && held.serial == 1);
    // Latest and held: the renderer gets a third slot, then the one it drew before that.
    const int b = s.acquire();
    MHF_CHECK(b >= 0 && b != a);
    s.publish(b);
    const int c = s.acquire();
    MHF_CHECK(c >= 0 && c != a && c != b);
    s.publish(c);
    const int d = s.acquire();
    MHF_CHECK(d == b); // a is held, c is the latest
    // The compositor holding a second slot (more than it may) leaves none: show nothing rather than draw into it.
    s.publish(d);
    const PictureSlots::Latched second = s.latch();
    MHF_CHECK(second.slot == b && second.serial == 4);
    const int e = s.acquire();
    MHF_CHECK(e == c);
    s.publish(e);
    MHF_CHECK(s.acquire() == -1);
    s.release(a);
    MHF_CHECK(s.acquire() == a);
    s.release(b);
    s.release(b); // too many releases are ignored
    s.release(7);
    s.publish(-1);
    MHF_CHECK(s.serial() == 5);
}

// A renderer and a compositor on threads of their own: every picture the compositor latches is whole (the renderer
// never draws into a slot that is the latest or held), and pictures come in order.
void slots_threads() {
    PictureSlots s;
    constexpr int kPictures = 20000;
    constexpr int kPixels = 64;
    std::array<std::array<std::uint64_t, kPixels>, PictureSlots::kSlots> pixels{}; // plain: races are bugs
    std::atomic<bool> done{false};
    int none = 0, torn = 0, backwards = 0, latched = 0;
    std::thread renderer([&] {
        for (std::uint64_t picture = 1; picture <= kPictures; ++picture) {
            const int slot = s.acquire();
            if (slot < 0) {
                ++none;
                --picture;
                std::this_thread::yield();
                continue;
            }
            for (std::uint64_t &p : pixels[static_cast<std::size_t>(slot)]) p = picture;
            s.publish(slot);
        }
        done = true;
    });
    std::thread compositor([&] {
        std::uint64_t last = 0;
        while (!done.load() || latched == 0) {
            const PictureSlots::Latched l = s.latch();
            if (l.slot < 0) continue;
            ++latched;
            if (l.serial < last) ++backwards;
            last = l.serial;
            // Read it a few times, as the GPU would until the compositor's fence: it must not change.
            for (int pass = 0; pass < 3; ++pass) {
                for (const std::uint64_t p : pixels[static_cast<std::size_t>(l.slot)]) {
                    if (p != l.serial) ++torn;
                }
            }
            s.release(l.slot);
        }
    });
    renderer.join();
    compositor.join();
    MHF_CHECK(none == 0);
    MHF_CHECK(torn == 0);
    MHF_CHECK(backwards == 0);
    MHF_CHECK(latched > 0);
    MHF_CHECK(s.serial() == kPictures);
    std::printf("slots: %d pictures, %d latched by the compositor\n", kPictures, latched);
}

} // namespace

int main() {
    layouts();
    slots_alone();
    slots_threads();
    return mhf::test::finish("split screen");
}
