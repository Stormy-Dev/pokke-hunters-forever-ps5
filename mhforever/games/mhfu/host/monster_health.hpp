#pragma once

// The large monsters' health (docs/06-mhfu-module.md section 9): for each large monster in the hunter's zone, its name
// and how much health it has left, read from the game on every host poll and shown at the top middle of the quest HUD
// (Frontend::set_monster_health). Which monsters and what a row says is in monster_health_logic.hpp.

#include "mhf/psp/runtime.hpp"
#include "overlay/song_panel.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <vector>

namespace mhf::mhfu {

class MonsterHealthReader {
public:
    // `load_names` gives the monsters' names by monster id (load_monster_names); it runs once, on a thread of its own,
    // the first time read() is asked while the enhancement is on.
    explicit MonsterHealthReader(std::function<std::vector<std::string>()> load_names) : load_names_(std::move(load_names)) {}

    // Whether this release has what it reads (games/mhfu/regions/<disc>/symbols.toml).
    [[nodiscard]] static bool mapped();
    // std::nullopt outside quests, while one of the game's menus is open, with no large monster in the hunter's zone,
    // while the names are still being read, or when the release does not map what it reads.
    [[nodiscard]] std::optional<overlay::MonsterHealthPanel> read(psp::Runtime &rt, bool numbers);

private:
    std::function<std::vector<std::string>()> load_names_;
    std::future<std::vector<std::string>> loading_;
    std::vector<std::string> names_;
    bool started_ = false, names_ready_ = false;
};

// The monsters' names from the menu text of the player's own disc (DATA.BIN files `reference_text` and `language_text`,
// see wiki::monster_names), by monster id; empty when the disc or the executable cannot be read.
[[nodiscard]] std::vector<std::string> load_monster_names(const std::filesystem::path &iso, const std::filesystem::path &executable,
                                                          std::uint32_t reference_text, std::uint32_t language_text);

} // namespace mhf::mhfu
