// The game menu (NEW GAME, CONTINUE, GALLERY, OPTIONS, DOWNLOAD, DATA INSTALL) without the rows that have no use here:
// DATA INSTALL while the disc image stands in for it (--data-install-from-disc), DOWNLOAD with --hide-download.
// demo_task.ovl has the number of its rows written into its code; call patches of the region map (mh_game_menu_*) stand
// where it moves its cursor and where it goes on to the next row it draws, and change the register it is about to use
// (found 2026-12-28, US and EU). The rows left keep their numbers, which the game goes by, and are drawn without a gap.
// Settled each time the menu opens: a row never comes or goes under the player's cursor.
#pragma once

#include <cstdint>

namespace mhf::mhfu {

class GameMenu {
public:
    static constexpr std::uint32_t kRows = 6, kDownload = 4, kDataInstall = 5;

    // The menu opens. `cursor`: the row it opens on, which the game keeps from the last time; the row to open on.
    [[nodiscard]] std::uint32_t opened(bool without_download, bool without_install, std::uint32_t cursor) {
        hidden_ = (without_download ? 1u << kDownload : 0u) | (without_install ? 1u << kDataInstall : 0u);
        return hidden(cursor) ? up(cursor) : cursor;
    }
    [[nodiscard]] bool hidden(std::uint32_t row) const { return row < kRows && (hidden_ >> row & 1u) != 0; }
    // The row above and the row below, round the ends.
    [[nodiscard]] std::uint32_t up(std::uint32_t row) const {
        do row = row == 0 ? kRows - 1 : row - 1;
        while (hidden(row));
        return row;
    }
    [[nodiscard]] std::uint32_t down(std::uint32_t row) const {
        do row = row + 1 < kRows ? row + 1 : 0;
        while (hidden(row));
        return row;
    }
    // Drawing: how many rows to leave out from `row` on, the one the game would draw next (kRows: it is done).
    [[nodiscard]] std::uint32_t skipped(std::uint32_t row) const {
        std::uint32_t count = 0;
        while (hidden(row + count)) ++count;
        return count;
    }

private:
    std::uint32_t hidden_ = 0; // a bit for each row
};

} // namespace mhf::mhfu
