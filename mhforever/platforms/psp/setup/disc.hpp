#pragma once

// From a disc image to what recompiling it needs: checks the image, prepares the plain executable with the installer's
// code (launcher/native/install), and reads the code overlays. The image is only ever read.

#include "iso9660.hpp"
#include "overlay_extraction.hpp"
#include "releases.hpp"
#include "search.hpp"
#include "status.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <vector>

namespace mhf::psp::setup {

// How far the files the game reads reach into the image. The disc's firmware update, which people take out, is not one.
[[nodiscard]] std::uint64_t needed_size(const IsoImage &image);

struct PreparedDisc {
    const Release *release = nullptr;
    std::vector<std::uint8_t> executable; // plain, as the recompiled code of the PC is made from
};

// Checks the image and prepares its executable (steps check_disc and decrypt).
[[nodiscard]] SetupError prepare_disc(const std::filesystem::path &image, PreparedDisc &out, const Control &control = {});

// Writes the executable where the game's program looks for it, unless the same one is there already.
[[nodiscard]] SetupError keep_executable(const PreparedDisc &disc, const std::filesystem::path &file);

// Hands every code overlay to `sink`, one at a time, in the order of the PC's tool (step extract), then checks them all
// together against the release: disc_changed when the image is not the disc's. Only use them when this returns no error.
[[nodiscard]] SetupError extract_disc(const std::filesystem::path &image, const PreparedDisc &disc,
                                      const std::function<bool(mhfu::ExtractedOverlay &&)> &sink, const Control &control = {});

// Both of the above without keeping the overlays: whether the image is still the disc's. For one that changed since it was
// set up; reads about 8 MB.
[[nodiscard]] SetupError verify_disc(const std::filesystem::path &image, PreparedDisc &out, const Control &control = {});

// The quick start: the image used the last time, by its path, size and time. `same` needs no check at all; `changed`:
// verify_disc() before it is played; `gone`: search again.
struct KnownDisc {
    enum class State { none, same, changed, gone };
    State state = State::none;
    std::filesystem::path file;
    std::string disc_id;
};
[[nodiscard]] KnownDisc known_disc(const Remembered &from);
bool remember_disc(Remembered &to, const std::filesystem::path &file, const std::string &disc_id); // once it is checked

} // namespace mhf::psp::setup
