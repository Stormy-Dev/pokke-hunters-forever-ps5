// SPDX-License-Identifier: GPL-3.0-or-later
#include "game_files.hpp"

#include "iso9660.hpp"
#include "param_sfo.hpp"
#include "psprecomp/elf32.hpp"

#include <exception>

namespace mhf::ps5 {

GameFilesCheck check_game_files(const std::filesystem::path &iso, const std::filesystem::path &exe, const std::string &disc_id,
                                std::uint32_t entry) {
    // The code in the package was made from one executable: with another its addresses mean nothing.
    try {
        const auto elf = psprecomp::Elf32Image::from_file(exe);
        if (elf.entry() != entry) {
            return {false, "MHF-PS5: executable.elf is from another game or region, this app needs " + disc_id + ".",
                    "executable.elf starts at " + std::to_string(elf.entry()) + ", expected " + std::to_string(entry)};
        }
    } catch (const std::exception &e) {
        return {false, "MHF-PS5: executable.elf is damaged or not the prepared file. Copy it again.", e.what()};
    }
    try {
        psp::IsoImage image(iso);
        if (image.needed_size() > image.image_size()) {
            return {true, "MHF-PS5: image.iso is incomplete, the game may close while playing. Copy it again.",
                    "image.iso has " + std::to_string(image.image_size()) + " bytes, its files need " +
                        std::to_string(image.needed_size())};
        }
        std::string id;
        if (const auto file = image.find("/PSP_GAME/PARAM.SFO")) {
            if (const auto sfo = psp::ParamSfo::parse(image.read_file(*file, 0, file->size))) id = sfo->string("DISC_ID");
        }
        // Only a word of warning: a patched disc may carry another code.
        if (id != disc_id) {
            return {true, "MHF-PS5: image.iso is " + (id.empty() ? "an unknown disc" : id) + ", this app was made for " + disc_id + ".",
                    "image.iso: DISC_ID \"" + id + "\""};
        }
    } catch (const std::exception &e) {
        return {false, "MHF-PS5: image.iso is damaged or not a PSP disc image. Copy it again.", e.what()};
    }
    return {};
}

} // namespace mhf::ps5
