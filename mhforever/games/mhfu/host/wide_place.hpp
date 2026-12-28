#pragma once

// Widescreen: the widest picture for where the game is (Frontend::set_widest). The scenery was built for the PSP's 480:272. In
// quests it goes on far enough to the sides. In the village it ends: from about 2.6:1 on there is black beside it, and at the
// farm the water does (looked at 2026-12-25 at 32:9, half a screen of a split one). When the camera leaves the hunter to show
// the village, it goes where nobody was meant to look sideways: those pictures keep to 16:9.

#include <cmath>

namespace mhf::mhfu {

inline constexpr float kWidestVillage = 64.0f / 27.0f; // "21:9"
inline constexpr float kWidestScene = 16.0f / 9.0f;

// How near the camera draws. The game keeps its camera off the walls by enough for the PSP's picture: what is nearer than
// kGameNear (along the view) is cut away, and in the corners that is 1.45 times as far from the eye. A wider picture's corners
// reach further to the sides (2.2 times at 32:9, half a screen of a split one), so they cut into a rock beside the camera and
// showed what is behind it (seen 2026-12-26). This nearer plane has its corners as far from the eye as the PSP's.
// Nearer also means that a wall's corner just in front of it lands further out on the screen, past the space the GE keeps
// triangles in, and the whole triangle was gone for a picture or two: a wide picture has a larger space (gpu/guard_band.hpp).
inline constexpr float kGameNear = 30.0f;
inline float near_for(float aspect) {
    constexpr float kPsp = 480.0f / 272.0f;
    constexpr float kUp = 0.5205671f; // tan of half the game's widest field of view (55 degrees)
    if (!(aspect > kPsp * 1.01f)) return kGameNear; // 16:9 is the PSP's shape but for a pixel or two
    const auto corner = [](float shape) { return std::sqrt(1.0f + kUp * kUp * (1.0f + shape * shape)); };
    return kGameNear * corner(kPsp) / corner(aspect);
}

class WidePlace {
public:
    // At every host poll: the time in seconds, whether the game is in the village's part (houses, halls and the farm
    // too) and how far from the hunter the picture looks (below 0: no hunter or no camera yet). 0: no limit.
    float widest(double now, bool village, float apart) {
        // Far away begins a scene, only right at the hunter ends it: a talk or a run moves the view a little.
        const bool other = village && apart >= 0.0f && (scene_ ? apart < kBack : apart > kAway);
        if (!village) scene_ = false;
        if (!other) since_ = -1.0;
        else if (since_ < 0.0) since_ = now;
        else if (now - since_ >= kSure) scene_ = !scene_, since_ = -1.0;
        return !village ? 0.0f : scene_ ? kWidestScene : kWidestVillage;
    }

private:
    static constexpr double kSure = 0.3; // while a place loads, the camera is somewhere else for a moment
    static constexpr float kAway = 700.0f, kBack = 250.0f;
    bool scene_ = false;
    double since_ = -1.0; // since when it looks the other way, below 0: it does not
};

} // namespace mhf::mhfu
