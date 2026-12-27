#pragma once

// The in-game menu's Guide (overlay/guide.hpp) for Freedom Unite: a page of controls and combos per weapon class, in our
// own words from players' notes (sources in docs: unofficial), and which page fits the weapon held.

#include "overlay/guide.hpp"

#include <vector>

namespace mhf::psp {
class Runtime;
}

namespace mhf::mhfu {

[[nodiscard]] std::vector<overlay::GuidePage> guide_pages();
// The page of the weapon held (-1: a gunner's, or not known) and, for the hunting horn, its notes and songs.
[[nodiscard]] overlay::GuideNow guide_now(psp::Runtime &rt);

} // namespace mhf::mhfu
