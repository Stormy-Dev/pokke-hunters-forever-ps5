// The game menu without DOWNLOAD and DATA INSTALL (games/mhfu/host/game_menu.hpp), for each of the four choices: the rows
// drawn, what Up and Down reach from each of them, and where the cursor is when the menu opens. No game data.

#include "game_menu.hpp"
#include "check.hpp"

#include <cstdint>
#include <vector>

using mhf::mhfu::GameMenu;
using Rows = std::vector<std::uint32_t>;

namespace {

// The rows the game draws, counting as it does.
Rows drawn(const GameMenu &menu) {
    Rows rows;
    std::uint32_t row = 0;
    do {
        rows.push_back(row++);
        row += menu.skipped(row);
    } while (row < GameMenu::kRows);
    return rows;
}

void check_menu(const GameMenu &menu, const Rows &rows) {
    MHF_CHECK(drawn(menu) == rows);
    for (std::size_t i = 0; i < rows.size(); ++i) {
        MHF_CHECK(menu.down(rows[i]) == rows[(i + 1) % rows.size()]);
        MHF_CHECK(menu.up(rows[i]) == rows[(i + rows.size() - 1) % rows.size()]);
    }
}

} // namespace

int main() {
    GameMenu menu;
    const Rows all{0, 1, 2, 3, 4, 5};
    check_menu(menu, all); // before it ever opened
    for (const std::uint32_t row : all) {
        MHF_CHECK(menu.opened(false, false, row) == row);
        MHF_CHECK(menu.opened(false, true, row) == (row == 5 ? 4 : row));
        MHF_CHECK(menu.opened(true, false, row) == (row == 4 ? 3 : row));
        MHF_CHECK(menu.opened(true, true, row) == (row >= 4 ? 3 : row));
    }
    check_menu(menu, {0, 1, 2, 3});
    (void)menu.opened(false, true, 0);
    check_menu(menu, {0, 1, 2, 3, 4});
    (void)menu.opened(true, false, 0); // a row in the middle
    check_menu(menu, {0, 1, 2, 3, 5});
    (void)menu.opened(false, false, 0); // the disc was refused since: the next time, the row is back
    check_menu(menu, all);
    MHF_CHECK(menu.opened(true, true, 77) == 77); // nothing the game has: left alone
    return mhf::test::finish("game_menu");
}
