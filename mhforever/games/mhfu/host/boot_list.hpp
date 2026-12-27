// Test autopilot (MHF_BOOT): which button takes the character list, as it opens after the title screen, to the character
// asked for. The list's cursor (0 to 2) is kept in three places, at addresses found in the US release: while they agree,
// Down until it is there, then Cross. The EU release keeps it elsewhere and the three read 0 there: a cursor that does
// not move in 3 s of Downs is not the list's, and neither is one the three disagree on. Then the presses go by the clock:
// the list opens on its first character and goes round, so the Downs already pressed count.
#pragma once

#include <cmath>
#include <cstdint>

namespace mhf::mhfu {

class BootList {
public:
    enum class Press { None, Down, Cross };
    enum class Mode { Cursor, StoodStill, Unknown }; // by the cursor, or by the clock and why

    // `u`: seconds since the list opened, never going back; `wanted`: the character, 0 to 2; `cursor`: the three places.
    Press step(double u, int wanted, const std::uint8_t (&cursor)[3]) {
        const int at = cursor[0];
        if (at != seen_) seen_ = at, moved_ = u;
        if (mode_ == Mode::Cursor) {
            if (cursor[1] != at || cursor[2] != at || at > 2) begin_clock(Mode::Unknown, u, wanted);
            else if (at != wanted && u - moved_ > 3.0) begin_clock(Mode::StoodStill, u, wanted);
        }
        Press press = Press::None;
        if (mode_ == Mode::Cursor) {
            if (std::fmod(u, 0.7) < 0.15) press = at == wanted ? Press::Cross : Press::Down;
        } else if (const double v = u - clock_from_; v >= 0.0 && std::fmod(v, 0.6) < 0.15) {
            press = static_cast<int>(v / 0.6) < downs_left_ ? Press::Down : Press::Cross;
        }
        if (press == Press::Down && last_ != Press::Down) ++downs_;
        last_ = press;
        return press;
    }
    [[nodiscard]] Mode mode() const { return mode_; }

private:
    void begin_clock(Mode why, double u, int wanted) {
        mode_ = why;
        clock_from_ = last_ == Press::None ? u : u + 0.3; // the button up first: a press held on is no new one
        downs_left_ = ((wanted - downs_) % 3 + 3) % 3;
    }

    Mode mode_ = Mode::Cursor;
    Press last_ = Press::None;
    int seen_ = -1, downs_ = 0, downs_left_ = 0;
    double moved_ = 0, clock_from_ = 0;
};

} // namespace mhf::mhfu
