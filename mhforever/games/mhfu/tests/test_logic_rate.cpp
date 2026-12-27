// The arithmetic of a higher logic frame rate (games/mhfu/host/logic_rate_logic.hpp): which frames make whole steps,
// an integer amount shared over the frames without loss, and floats divided. No game data.

#include "check.hpp"
#include "logic_rate_logic.hpp"

#include <cstdint>

using namespace mhf::mhfu;

int main() {
    // Factor 1: every frame makes the whole steps.
    FrameGate gate;
    for (int i = 0; i < 5; ++i, gate.advance()) MHF_CHECK(gate.open());
    // Factor 4: one frame in four, the same frames whatever asks.
    gate.set_factor(4);
    int open = 0;
    for (int i = 0; i < 400; ++i, gate.advance()) open += gate.open() ? 1 : 0;
    MHF_CHECK(open == 100);
    gate.set_factor(0); // treated as 1
    MHF_CHECK(gate.factor() == 1 && gate.open());

    // The camera's turn, 0x47E a frame at 30 fps: four frames at 120 add up to it exactly, both ways.
    IntegerShare share;
    std::int32_t sum = 0;
    for (int i = 0; i < 4; ++i) {
        const std::int32_t part = share.share(0x47E, 4);
        MHF_CHECK(part == 287 || part == 288);
        sum += part;
    }
    MHF_CHECK(sum == 0x47E);
    sum = 0;
    for (int i = 0; i < 4; ++i) sum += share.share(-0x47E, 4); // the other way starts afresh
    MHF_CHECK(sum == -0x47E);
    // Over many frames nothing is lost.
    sum = 0;
    for (int i = 0; i < 1000; ++i) sum += share.share(7, 4);
    MHF_CHECK(sum == 1750);
    // At factor 1 the amount is the amount.
    MHF_CHECK(share.share(0x47E, 1) == 0x47E);
    // 60 fps halves exactly.
    sum = 0;
    for (int i = 0; i < 2; ++i) sum += share.share(0x47E, 2);
    MHF_CHECK(sum == 0x47E);

    MHF_CHECK(divided(2.0f, 1) == 2.0f);
    MHF_CHECK(divided(2.0f, 2) == 1.0f);
    MHF_CHECK(divided(2.0f, 4) == 0.5f);
    return mhf::test::finish("mhfu_logic_rate");
}
