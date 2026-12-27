#pragma once

// A game's handbook in the in-game menu (the Guide section): pages of short rows, one page per weapon for instance.
// Console- and game-independent: the game's host gives the pages once (Frontend::set_guide) and, while playing, which
// page fits what the player holds and rows read from the game for it (Frontend::set_guide_now).

#include <string>
#include <vector>

namespace mhf::overlay {

struct GuideRow {
    bool heading = false; // a title for the rows below
    std::string text;
};

struct GuidePage {
    std::string name;     // its button in the list
    std::string subtitle; // under the section's title while the page is open
    std::vector<GuideRow> rows;
};

// What the game knows now: the page of what the player holds (-1 none) and rows of the game's own for it, shown at
// the end of that page (the hunting horn's songs).
struct GuideNow {
    int page = -1;
    std::vector<GuideRow> rows;
};

} // namespace mhf::overlay
