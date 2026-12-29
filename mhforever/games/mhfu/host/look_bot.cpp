#include "look_bot.hpp"

#include "mhf/psp/late_flips.hpp"

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace mhf::mhfu {
namespace {

constexpr std::uint32_t kViewEye = 2880, kViewTarget = 2896; // in the camera drawn, float x, y, z (fight_bot.cpp)
constexpr std::uint32_t kControlYaw = 0x80; // u16 in the camera control (fight_bot.cpp)
constexpr double kDegrees = 57.29577951308232;
constexpr int kSettleFrames = 4; // a pushed stick shows two or three frames later

std::uint64_t look_seed() {
    static const std::uint64_t seed = [] {
        const char *v = std::getenv("MHF_LOOK_SEED");
        return v != nullptr ? std::strtoull(v, nullptr, 10) : 1ull;
    }();
    return seed;
}

} // namespace

int look_level() {
    static const int level = [] {
        const char *v = std::getenv("MHF_LOOK");
        return v != nullptr ? std::atoi(v) : 0;
    }();
    return level;
}

void LookDriver::frame(psp::Runtime &rt, int player, bool quest, std::uint32_t view, double seconds, bool may) {
    if (!made_) bot_ = look::LookBot(look_seed(), player), made_ = true;
    const double now = static_cast<double>(rt.now_us()) / 1e6;
    const auto &m = rt.memory();

    // The view as it is now: what the frame before pushed.
    bool known = false;
    double yaw = 0.0, pitch = 0.0, away = 0.0;
    if (view != 0 && m.contains(view + kViewEye, kViewTarget + 12 - kViewEye)) {
        double to[3];
        for (std::uint32_t i = 0; i < 3; ++i)
            to[i] = static_cast<double>(std::bit_cast<float>(m.load32(view + kViewTarget + i * 4))) -
                    static_cast<double>(std::bit_cast<float>(m.load32(view + kViewEye + i * 4)));
        const double flat = std::hypot(to[0], to[2]);
        if (flat > 1.0) {
            known = true;
            away = std::hypot(flat, to[1]);
            yaw = std::atan2(to[0], to[2]) * kDegrees;
            pitch = std::atan2(to[1], flat) * kDegrees;
        }
    }
    double step = 0.0;
    if (known && view_known_) step = std::remainder(yaw - yaw_, 360.0);
    const double steered = control_ != 0 && m.contains(control_ + kControlYaw, 2) ? m.load16(control_ + kControlYaw) * 360.0 / 65536.0 : steered_;
    const double steered_step = std::remainder(steered - steered_, 360.0);
    steered_ = steered;
    if (look_level() >= 2 && known)
        std::fprintf(stderr, "[view] p%d %.3f %s yaw %.2f pitch %.2f step %.2f stick %+.2f %+.2f steered %.2f eye %.0f away\n", player, now, quest ? "quest" : "village",
                     yaw, pitch, step, static_cast<double>(push_.x), static_cast<double>(push_.y), steered_step, away);
    if (measuring_ && known && view_known_) {
        turned_ += step;
        tilted_ += pitch - pitch_;
        most_ = std::max(most_, std::abs(step));
        most_steered_ = std::max(most_steered_, std::abs(steered_step));
    }
    view_known_ = known;
    yaw_ = yaw, pitch_ = pitch;

    const auto tell = [&] {
        std::fprintf(stderr, "[look p%d] %s swing %u from %.2f s for %.2f s: turned %+.1f degrees, tilted %+.1f, at most %.1f a frame (steered %.1f), stick %+.2f %+.2f%s\n",
                     player, quest_ ? "quest" : "village", number_, from_, until_ - from_, turned_, tilted_, most_, most_steered_, static_cast<double>(told_.x),
                     static_cast<double>(told_.y), cut_ ? ", cut short" : "");
        measuring_ = false;
    };
    const bool free = may && has_pad_ && known;
    has_pad_ = false;
    push_ = bot_.frame(seconds, free, quest ? 1 : 0);
    if (bot_.ended() && measuring_) until_ = now, cut_ = bot_.cut(), settle_ = kSettleFrames;
    else if (settle_ > 0 && --settle_ == 0 && measuring_) tell();
    if (bot_.began()) {
        if (measuring_) tell();
        told_ = bot_.now(), number_ = bot_.number(), quest_ = quest;
        from_ = now, until_ = now, settle_ = 0;
        turned_ = tilted_ = most_ = most_steered_ = 0.0;
        measuring_ = true;
    }
    psp::gpu::LateFlips::turning(player - 1, measuring_);
}

std::uint32_t LookDriver::hold(psp::ControllerState &pad) const {
    if (push_.x == 0.0f && push_.y == 0.0f) return 0;
    pad.right_stick_x = push_.x;
    pad.right_stick_y = push_.y;
    constexpr float kPressesDpad = 0.5f; // the frontend's map_input
    std::uint32_t pressed = 0;
    if (push_.x < -kPressesDpad) pressed |= psp::buttons::kLeft;
    if (push_.x > kPressesDpad) pressed |= psp::buttons::kRight;
    if (push_.y < -kPressesDpad) pressed |= psp::buttons::kUp;
    if (push_.y > kPressesDpad) pressed |= psp::buttons::kDown;
    const std::uint32_t own = pad.buttons;
    pad.buttons |= pressed;
    return pressed & ~own;
}

} // namespace mhf::mhfu
