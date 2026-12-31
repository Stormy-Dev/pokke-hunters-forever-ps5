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

// Which of two texture packs the menu was left at ("option.texturePackUsed", session.cpp): its name, empty when it was not chosen.
[[nodiscard]] std::string saved_texture_pack(std::istream &in);
// The arguments for the texture packs the game's menu offers, in this order. `there`: its file is; else it can be made. `used`: the name of
// the one the menu was left at, empty for none; `started`: the file chosen before the game, empty for the original textures.
struct PackChoice {
    std::string name, file;
    bool there{};
};
[[nodiscard]] std::vector<std::string> texture_pack_args(const std::vector<PackChoice> &packs, const std::string &used, const std::string &started);
// The saved file without the menu's say in the texture packs: the player has just chosen anew, before the game.
[[nodiscard]] std::string without_texture_choice(std::istream &in);
// The settings with HDR as the setup's answer has it.
[[nodiscard]] std::string with_hdr_choice(std::istream &in, bool on);

// Adds the player's own arguments (args.txt, one per line, # for a comment) after everything else, so that they win, and then
// the console's frame rate when none was chosen. The experimental --logic-fps runs alone: with it in args.txt the saved frame
// rate goes, unless args.txt has a --fps too.
void add_extra_args(std::vector<std::string> &args, std::istream &extra);

} // namespace mhf::ps5
