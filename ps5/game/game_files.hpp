// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace mhf::ps5 {

// What is wrong with the player's own files, before the game starts with them: otherwise it would close without a word,
// at the start or in the middle of a hunt.
struct GameFilesCheck {
    bool playable{true}; // false: do not start
    std::string note;    // for the player, empty when all is well
    std::string detail;  // for the log
};

// `disc_id` and `entry`: the game this package was built from (the entry point of its executable).
GameFilesCheck check_game_files(const std::filesystem::path &iso, const std::filesystem::path &exe, const std::string &disc_id,
                                std::uint32_t entry);

} // namespace mhf::ps5
