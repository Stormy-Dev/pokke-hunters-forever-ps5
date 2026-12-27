// SPDX-License-Identifier: GPL-3.0-or-later
// What the player chose in the game's own menu, kept from one start to the next. On a PC the launcher reads the file the
// game writes (--controls-file, platforms/psp/frontend/session.cpp save_controls) into its settings and turns them into
// the game's arguments (launcher/native/launcher.cpp); the PS5 has no launcher, so the title does the same here.
#pragma once

#include <istream>
#include <string>
#include <vector>

namespace mhf::ps5 {

// The arguments for the settings in a saved file: the controller bindings, the volumes, the video and shadow settings
// and the game's enhancements (the launcher's names and defaults). Unknown lines and bad values are left out.
[[nodiscard]] std::vector<std::string> saved_settings_args(std::istream &in);

} // namespace mhf::ps5
