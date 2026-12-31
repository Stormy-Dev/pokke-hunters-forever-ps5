// The controller's vibration (games/mhfu/host/rumble_logic.hpp): what is felt and what is not. Made-up numbers.

#include "check.hpp"
#include "rumble_logic.hpp"

using namespace mhf::mhfu;

int main() {
    const RumbleView calm{100, 100, 0, 0, 0.0};
    const auto after = [&](RumbleView now, float strength = 1.0f, RumbleView before = RumbleView{100, 100, 0, 0, 0.0}) {
        RumbleLogic logic;
        MHF_CHECK(!logic.next(before, strength)); // the first look compares with nothing
        return logic.next(now, strength);
    };
    MHF_CHECK(!after(calm));

    // A hard hit is felt, the harder the longer and the stronger. Scratches, poison, healing and a meal are not.
    const auto some = after({80, 100, 0, 0, 0.0}), hard = after({40, 100, 0, 0, 0.0});
    MHF_CHECK(some && hard && hard->low > some->low && hard->ms > some->ms);
    MHF_CHECK(!after({99, 100, 0, 0, 0.0}) && !after({90, 100, 0, 0, 0.0}));
    MHF_CHECK(!after({100, 100, 0, 0, 0.0}, 1.0f, {50, 100, 0, 0, 0.0}));
    MHF_CHECK(!after({100, 150, 0, 0, 0.0}, 1.0f, {150, 100, 0, 0, 0.0}));

    // Thrown: felt once. A roar (2/7), a tremor (2/15), dizziness (2/19), the hunter's own moves (1/4): never.
    MHF_CHECK(after({100, 100, 2, 2, 0.0}) && after({100, 100, 2, 5, 0.0}));
    for (const int step : {0, 6, 7, 15, 19}) MHF_CHECK(!after({100, 100, 2, static_cast<std::uint8_t>(step), 0.0}));
    MHF_CHECK(!after({100, 100, 1, 4, 0.0}));

    // Hit, thrown and hit again within two seconds: one pulse; later there is another.
    RumbleLogic fight;
    (void)fight.next(calm, 1.0f);
    MHF_CHECK(fight.next({70, 100, 0, 0, 1.0}, 1.0f));
    MHF_CHECK(!fight.next({70, 100, 2, 2, 1.1}, 1.0f));
    MHF_CHECK(!fight.next({40, 100, 2, 2, 2.0}, 1.0f));
    MHF_CHECK(fight.next({10, 100, 2, 2, 3.5}, 1.0f));

    // The player's choice.
    MHF_CHECK(!after({40, 100, 0, 0, 0.0}, 0.0f));
    const auto soft = after({40, 100, 0, 0, 0.0}, 0.4f);
    MHF_CHECK(soft && soft->low < hard->low && soft->ms == hard->ms);
    MHF_CHECK(mhf::mhfu::rumble_strength(0) == 0.0f && mhf::mhfu::rumble_strength(1) < mhf::mhfu::rumble_strength(2) &&
              mhf::mhfu::rumble_strength(2) < mhf::mhfu::rumble_strength(3));

    // A new quest's hunter is not compared with the last one's.
    fight.reset();
    MHF_CHECK(!fight.next({5, 100, 0, 0, 90.0}, 1.0f));
    return 0;
}
