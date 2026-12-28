#pragma once

// The file of the game's code between the look whether it fits and the loader: some 33 MB, read and checked once a start.

#include "game_module.hpp"
#include "image.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace mhf::mhfu {

// Whether `file` is direct code, whole, and of this version, this disc and this executable.elf: `result` says what is wrong.
// What was read is kept for load_code_file, until then or until the next look.
struct CodeFileLook {
    bool direct = false; // false: another kind of file, or none
    psp::module::Result result;
    std::string overlays; // FileHeader::overlays, when it fits
};
[[nodiscard]] CodeFileLook look_at_code_file(std::string_view disc, const std::filesystem::path &file, const std::filesystem::path &executable);

// The same, and into `image` when it fits; reads nothing again that is unchanged since the look.
[[nodiscard]] CodeFileLook load_code_file(std::string_view disc, const std::filesystem::path &file, const std::filesystem::path &executable,
                                          psp::direct::Image &image, std::uint32_t ram);

// Lets go of what a look kept.
void forget_code_file() noexcept;

} // namespace mhf::mhfu
