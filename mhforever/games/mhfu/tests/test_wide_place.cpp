// The widest picture for where the game is (host/wide_place.hpp). No game data.
#include "wide_place.hpp"

#include <cmath>
#include <cstdio>
#include <initializer_list>

int main() {
    using namespace mhf::mhfu;
    int failed = 0;
    const auto check = [&](const char *what, float got, float want) {
        if (got != want) ++failed, std::printf("FAIL %s: %.3f, expected %.3f\n", what, static_cast<double>(got), static_cast<double>(want));
    };
    WidePlace p;
    check("a quest has no limit", p.widest(0.0, false, 0.0f), 0.0f);
    check("a quest's own scenes neither", p.widest(5.0, false, 5000.0f), 0.0f);
    check("the village", p.widest(10.0, true, 20.0f), kWidestVillage);
    check("a camera away for a moment is no scene", p.widest(10.1, true, 3000.0f), kWidestVillage);
    check("nor when it came back", p.widest(10.2, true, 20.0f), kWidestVillage);
    check("counted anew", p.widest(10.45, true, 3000.0f), kWidestVillage);
    check("still", p.widest(10.6, true, 3000.0f), kWidestVillage);
    check("a scene", p.widest(10.8, true, 3000.0f), kWidestScene);
    check("near the hunter it goes on", p.widest(20.0, true, 500.0f), kWidestScene);
    check("crossing the hunter does not end it", p.widest(20.1, true, 100.0f), kWidestScene);
    check("away again", p.widest(20.2, true, 3000.0f), kWidestScene);
    check("just back", p.widest(30.0, true, 20.0f), kWidestScene);
    check("back at the hunter", p.widest(30.4, true, 20.0f), kWidestVillage);
    check("a talk looks aside", p.widest(40.0, true, 500.0f), kWidestVillage);
    check("for long", p.widest(50.0, true, 500.0f), kWidestVillage);
    check("loading, no hunter", p.widest(60.0, true, -1.0f), kWidestVillage);
    check("loading for long", p.widest(70.0, true, -1.0f), kWidestVillage);
    check("a scene once more", (p.widest(80.0, true, 3000.0f), p.widest(80.5, true, 3000.0f)), kWidestScene);
    check("off to a quest", p.widest(81.0, false, 20.0f), 0.0f);
    check("and home", p.widest(90.0, true, 20.0f), kWidestVillage);

    // The near plane: the game's own for the PSP's shape and 16:9, nearer for wider ones, its corners no further away.
    check("the PSP's near plane", near_for(480.0f / 272.0f), kGameNear);
    check("16:9 keeps it", near_for(16.0f / 9.0f), kGameNear);
    const auto corner = [](float aspect) {
        const float up = std::tan(27.5f * 3.14159265f / 180.0f);
        return near_for(aspect) * std::sqrt(1.0f + up * up * (1.0f + aspect * aspect));
    };
    for (const float aspect : {64.0f / 27.0f, 32.0f / 9.0f, 5.0f}) {
        check("a wider one is nearer", near_for(aspect) < kGameNear ? 1.0f : 0.0f, 1.0f);
        check("its corners are as far as the PSP's", std::abs(corner(aspect) - corner(480.0f / 272.0f)) < 0.01f ? 1.0f : 0.0f, 1.0f);
    }
    std::printf("wide place: %d failed\n", failed);
    return failed == 0 ? 0 : 1;
}
