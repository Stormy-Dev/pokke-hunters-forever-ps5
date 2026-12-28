#include "places.hpp"

namespace mhf::psp::setup {

std::vector<Place> usual_places(const Layout &layout, bool wide) {
    std::vector<Place> places;
    // games/<disc>/image.iso and textures/<disc>/ are two folders down.
    places.push_back({layout.app_data, 2, Medium::internal, false});
    if (!layout.package_data.empty()) places.push_back({layout.package_data, 2, Medium::internal, false});
    for (const Drive &d : layout.drives) {
        for (const char *folder : {"mhforever", "PSP/GAME", "PSP/TEXTURES"}) places.push_back({d.root / folder, 2, d.medium, false});
        // PSP5, a PSP emulator for the PS5, keeps its memory stick here.
        for (const char *folder : {"GAME", "TEXTURES"}) {
            if (d.medium == Medium::internal) places.push_back({d.root / "homebrew/PPSA99131/memstick/PSP" / folder, 1, d.medium, false});
        }
    }
    if (wide) {
        for (const Drive &d : layout.drives) places.push_back({d.root, 4, d.medium, true});
    }
    return places;
}

std::filesystem::path copied_image(const std::filesystem::path &app_data, const std::string &disc_id) {
    return app_data / "games" / disc_id / "image.iso";
}

} // namespace mhf::psp::setup
