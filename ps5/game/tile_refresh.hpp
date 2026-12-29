// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The home screen's tile shows the app's own icon, or the game's original one when the player wants that (the setup asks). The one wanted
// goes into the title's folder (tile_icon.hpp makes the game's from the texture pack; the app's own lies there a second time, as icon.png); the home
// screen has copies of its own, made when the title was registered. Two ways to those, the simple one first:
//  1. write the title's own copies. Known to end at the sandbox on the consoles seen so far; the log says how it went.
//  2. compare the picture ShadowMountPlus has for the title with the one wanted, and when it is another one, start a small program
//     outside the sandbox (tile/tile_helper.c) that writes them. With `may_register` it also has the title registered again after
//     the game's end, once for each picture: off, as long as nobody has seen that the copies alone are not enough.
// The loader is the one on port 9021. It may listen on the console only; the Payload Manager (8084) starts everything through it
// too, so it is no other way. Without a loader nothing happens: the tile stays as it is, and the game does not mind.

#include <filesystem>
#include <functional>
#include <string>

namespace mhf::ps5 {

struct TilePlaces {
    std::string title_id;            // "PPSA20011"
    std::filesystem::path title_dir; // the app's folder, with sce_sys/icon0.png, icon.png and tile.elf
    std::filesystem::path data;      // /data/mhforever: tile.request (for the helper), tile-tried.txt, tile-registered.txt, original-icon.png and .txt
    std::filesystem::path system = "/"; // another folder in the tests
    int loader_port = 9021;
    int shadow_mount_port = 0;       // 0: as its config.ini says, else its usual one
    bool may_register = false;       // take the title off the home screen and add it again
};

// Brings the game's original icon, from the texture pack `pack` for the release `disc`, to the tile. With an empty `pack`, or one that
// gives no such icon, the app's own comes back, which does nothing where the tile has it. True when the tile gets the original one anew.
// A helper that did not help is tried once more, then no longer (tile-tried.txt; forgotten once the tile is right).
bool refresh_tile(const TilePlaces &places, const std::filesystem::path &pack, const std::string &disc,
                  const std::function<void(const std::string &)> &log);

// The second part, for a picture that lies in the title's folder already.
// `sure`: false when it is only worth the helper if ShadowMountPlus says that the tile has another.
bool bring_to_tile(const TilePlaces &places, const std::function<void(const std::string &)> &log, bool sure = true);

} // namespace mhf::ps5
