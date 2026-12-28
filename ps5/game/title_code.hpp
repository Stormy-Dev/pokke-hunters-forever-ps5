// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "setup_flow.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace mhf::ps5 {

// Where this build's game code comes from (GameCode, setup/setup_flow.hpp):
//   built with recompiled code: it is in the program, nothing is made;
//   built without (MHF_MHFU_MODULE): the console translates it from the player's disc into games/<disc>/mhfu-<disc>.code;
//   with -DMHF_PS5_DEV_MODULE=ON as well: a game module a PC made (games/<disc>/mhfu-<disc>.so). For development only,
//   never in a package for players.
[[nodiscard]] std::unique_ptr<GameCode> game_code();
[[nodiscard]] const char *game_code_name(); // for the log
[[nodiscard]] std::filesystem::path title_code_file(const std::filesystem::path &folder, const std::string &disc);

} // namespace mhf::ps5
