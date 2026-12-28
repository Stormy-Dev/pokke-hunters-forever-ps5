#pragma once

// Where to look for the player's files, in this order (drafted for the PS5; other consoles have the same kinds of places).

#include "search.hpp"

#include <filesystem>
#include <vector>

namespace mhf::psp::setup {

struct Drive {
    std::filesystem::path root; // "/data", "/mnt/ext1", "/mnt/usb0"
    Medium medium = Medium::internal;
};

struct Layout {
    std::filesystem::path app_data;     // the app's own folder for the player's files: the one the instructions name
    std::filesystem::path package_data; // files a store puts into the app ("/app0/GameData"); may be empty
    std::vector<Drive> drives;          // those there now, the best to play from first
};

// The app's folders, then the usual folders of each drive, and with `wide` the drives themselves. Without it the search is
// cheap enough to repeat every few seconds while the player copies.
[[nodiscard]] std::vector<Place> usual_places(const Layout &layout, bool wide);

// Where an image copied from a USB drive goes. Images on other drives stay where they are.
[[nodiscard]] std::filesystem::path copied_image(const std::filesystem::path &app_data, const std::string &disc_id);

} // namespace mhf::psp::setup
