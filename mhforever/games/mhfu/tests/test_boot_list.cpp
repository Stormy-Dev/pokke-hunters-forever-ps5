// The boot autopilot in the character list (games/mhfu/host/boot_list.hpp), against a made-up list that goes round its
// three characters: it takes the one asked for, whether the cursor can be read (US), reads 0 for ever (EU) or is
// something else altogether. No game data.

#include "boot_list.hpp"
#include "check.hpp"

#include <cstdint>
#include <cstdio>

using mhf::mhfu::BootList;

namespace {

enum class Cursor { Read, Zero, Disagree };

// Plays the list at 30 steps a second as the game takes a button (once each time it goes down). The character chosen, or
// -1 when nothing was in 15 s.
int chosen(Cursor kind, int opens_on, int wanted, BootList::Mode &mode) {
    BootList list;
    int at = opens_on;
    BootList::Press held = BootList::Press::None;
    for (int frame = 0; frame < 15 * 30; ++frame) {
        const auto c = static_cast<std::uint8_t>(at);
        const std::uint8_t read[3] = {kind == Cursor::Zero ? std::uint8_t{0} : c, kind == Cursor::Zero ? std::uint8_t{0} : c,
                                      kind == Cursor::Read ? c : kind == Cursor::Zero ? std::uint8_t{0} : std::uint8_t{77}};
        const BootList::Press press = list.step(frame / 30.0, wanted, read);
        mode = list.mode();
        if (press != held && press == BootList::Press::Down) at = (at + 1) % 3;
        if (press != held && press == BootList::Press::Cross) return at;
        held = press;
    }
    return -1;
}

} // namespace

int main() {
    BootList::Mode mode{};
    for (int wanted = 0; wanted < 3; ++wanted) {
        // US: the list opens on the character played last.
        for (int opens_on = 0; opens_on < 3; ++opens_on) {
            MHF_CHECK(chosen(Cursor::Read, opens_on, wanted, mode) == wanted);
            MHF_CHECK(mode == BootList::Mode::Cursor);
        }
        // EU: the addresses read 0. For the first character that is what is looked for, taken at once.
        const int eu = chosen(Cursor::Zero, 0, wanted, mode);
        std::printf("EU, character %d asked for: %d\n", wanted + 1, eu + 1);
        MHF_CHECK(eu == wanted);
        MHF_CHECK(mode == (wanted == 0 ? BootList::Mode::Cursor : BootList::Mode::StoodStill));
        MHF_CHECK(chosen(Cursor::Disagree, 0, wanted, mode) == wanted);
        MHF_CHECK(mode == BootList::Mode::Unknown);
    }
    return mhf::test::finish("boot_list");
}
