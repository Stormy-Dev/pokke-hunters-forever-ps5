// SPDX-License-Identifier: GPL-3.0-or-later
// The controller's light as the hunter's health (light_logic.hpp).
#include "light_logic.hpp"

#include "check.hpp"

using namespace mhf::mhfu;

namespace {

// A hunter with a controller: plays on at 30 views a second and keeps what the light shows.
struct Player {
    LightLogic logic;
    LightView view{LightPlace::Quest, 100, 100};
    LightStyle style = LightStyle::Jade;
    bool alone = true;
    double now = 100.0;
    int light = LightLogic::kSystem, changes = 0;
    void play(double seconds) {
        for (const double end = now + seconds; now < end; now += 1.0 / 30.0)
            if (const auto c = logic.next(view, style, alone, now)) light = *c, ++changes;
    }
    int red() const { return light >> 16 & 255; }
    int green() const { return light >> 8 & 255; }
};

} // namespace

int main() {
    Player p;
    p.play(3.0);
    MHF_CHECK(p.light == 0x2FBF71);
    const int still = p.changes;
    p.play(3.0);
    MHF_CHECK(p.changes == still); // nothing new: the controller is left alone

    // Hit: red at once, then the new health's colour.
    p.view.health = 50;
    p.play(0.2);
    MHF_CHECK(p.red() > 200 && p.green() < 110);
    p.play(4.0);
    MHF_CHECK(p.light == 0xE8A21C);

    // Poison and slow recovery do not flash: the light only glides.
    int most = 0;
    for (int i = 0; i < 6; ++i) {
        --p.view.health;
        p.play(0.5);
        most = std::max(most, p.red() - 0xE8);
    }
    MHF_CHECK(most <= 0);

    // A potion, filled over some frames, shimmers; the shimmer goes.
    int brightest = 0;
    for (int i = 0; i < 15; ++i) {
        p.view.health += 2;
        p.play(0.034);
        brightest = std::max(brightest, p.light & 255);
    }
    p.play(0.2);
    brightest = std::max(brightest, p.light & 255);
    MHF_CHECK(brightest > 100);
    p.play(4.0);
    MHF_CHECK((p.light & 255) < 0x71);

    // Little left: a steady deep red. Faint: dark. Up again: back, and no flash for either.
    p.view.health = 5;
    p.play(5.0);
    MHF_CHECK(p.light == 0xE00404);
    p.view.health = 20; // red already here, and an orange red at 30
    p.play(5.0);
    MHF_CHECK(p.red() > 200 && p.green() <= 5);
    p.view.health = 30;
    p.play(5.0);
    MHF_CHECK(p.red() > 200 && p.green() > 40 && p.green() < 60);
    p.view.health = 0;
    p.play(2.0);
    MHF_CHECK(p.light == 0);
    p.view.health = 100;
    p.play(0.3);
    MHF_CHECK(p.green() > p.red() && p.green() < 0xBF);
    p.play(2.0);
    MHF_CHECK(p.light == 0x2FBF71);

    // Loading between two areas keeps it. Town: warm alone, the player's own colour with others. Off: the console's.
    p.view.place = LightPlace::Paused;
    p.play(1.0);
    MHF_CHECK(p.light == 0x2FBF71);
    p.view.place = LightPlace::Town;
    p.play(0.1);
    MHF_CHECK(p.light == LightLogic::kTown);
    p.alone = false;
    p.play(0.1);
    MHF_CHECK(p.light == LightLogic::kSystem);
    p.view.place = LightPlace::Quest;
    p.play(3.0);
    MHF_CHECK(p.light == 0x2FBF71);
    p.style = LightStyle::Off;
    p.play(0.1);
    MHF_CHECK(p.light == LightLogic::kSystem);

    // More than 100 health (food): full is what the hunter has now.
    Player q;
    q.view = {LightPlace::Quest, 150, 150};
    q.play(3.0);
    MHF_CHECK(q.light == 0x2FBF71);
    q.view = {LightPlace::Quest, 100, 100};
    q.play(0.1);
    MHF_CHECK(q.light == 0x2FBF71); // the food's health is over: not a hit

    // The camp fire: burns down with the health, flares pale at a hit, breathes below a quarter, warm in town.
    Player f;
    f.style = LightStyle::Embers;
    f.play(3.0);
    MHF_CHECK(f.light == 0xFFB347);
    f.view.health = 50;
    f.play(0.15);
    MHF_CHECK(f.red() > 240 && f.green() > 200);
    f.play(5.0);
    MHF_CHECK(f.light == 0xE8560D);
    const int calm = f.changes;
    f.play(2.0);
    MHF_CHECK(f.changes == calm);
    f.view.health = 10;
    f.play(6.0);
    int low = 255, high = 0, green = 0;
    for (int i = 0; i < 90; ++i) f.play(1.0 / 30.0), low = std::min(low, f.red()), high = std::max(high, f.red()), green = std::max(green, f.green());
    MHF_CHECK(low >= 0x90 && low < 0x98 && high > 0xE0 && green < 8); // red all the breath long, never orange
    f.view.health = 0;
    f.play(2.0);
    MHF_CHECK(f.light == 0);
    f.view.place = LightPlace::Town;
    f.play(0.1);
    MHF_CHECK(f.light == LightLogic::kTownFire);
    return 0;
}
