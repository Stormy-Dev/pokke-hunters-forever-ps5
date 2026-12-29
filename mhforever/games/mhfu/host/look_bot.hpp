#pragma once

// MHF_LOOK=1: every player of a test run turns the camera now and then as a person does, while standing, walking and
// fighting (the swings are look_bot_logic.hpp's). It only holds the right stick, on the way a controller's goes: the axes
// for --analog-camera and the d-pad they press past the half; without --analog-camera the game's own d-pad camera turns, at
// its one speed. It needs a scripted input for the player (--input, --input-p2, ...), as the rest of the autopilot does.
// The stick is let go while a menu, a scene or a loading has the pad.
// MHF_LOOK_SEED=<n> (1): other swings; the same number gives every run the same ones, each player their own.
//
// A line for each swing: "[look p1] quest swing 3 from 41.20 s for 1.93 s: turned +142.6 degrees, tilted -3.1, at most 3.2 a
// frame (steered 3.1), stick +0.95 -0.24" (seconds of the run as in [late]; "cut short" when the pad was taken away). The
// angles are the view's; "steered" is the camera control's, which the stick turns: when the view steps farther, the game
// moved the eye for its own reasons (a wall, a slope). MHF_LOOK=2 adds every frame ([view]). [late] and [pictures] tell what happened while the view turned (late_flips.hpp).

#include "look_bot_logic.hpp"
#include "mhf/psp/host.hpp"
#include "mhf/psp/runtime.hpp"

#include <cstdint>

namespace mhf::mhfu {

[[nodiscard]] int look_level(); // MHF_LOOK, 0: off

class LookDriver { // one game's (Runtime::state)
public:
    // The camera whose control is at `control` has copied the pad this frame and took all of it.
    void camera_took_pad(std::uint32_t control) { has_pad_ = true, control_ = control; }
    // One logic frame, `seconds` of game time long. `view`: the camera drawn (hunter_view_camera), 0 when there is none.
    void frame(psp::Runtime &rt, int player, bool quest, std::uint32_t view, double seconds, bool may);
    // Puts the stick into the pad; the d-pad buttons that are the stick's, not the d-pad's own.
    std::uint32_t hold(psp::ControllerState &pad) const;

private:
    look::LookBot bot_;
    look::Push push_;
    look::Swing told_; // the swing measured now, or the last
    std::uint32_t number_ = 0;
    bool made_ = false, has_pad_ = false, quest_ = false, measuring_ = false, cut_ = false;
    int settle_ = 0; // frames until the view has come to rest after a swing
    double from_ = 0.0, until_ = 0.0;
    bool view_known_ = false;
    std::uint32_t control_ = 0;
    double yaw_ = 0.0, pitch_ = 0.0, steered_ = 0.0; // the last frame's view and control, degrees
    double turned_ = 0.0, tilted_ = 0.0, most_ = 0.0, most_steered_ = 0.0;
};

} // namespace mhf::mhfu
