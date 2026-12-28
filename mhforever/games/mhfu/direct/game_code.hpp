#pragma once

// From a checked disc image to the game's code in a file, on the machine that plays it (docs/25-direct-code.md): what a
// setup screen calls. The rest of the setup is in platforms/psp/setup.

#include "disc.hpp"
#include "status.hpp"

#include <filesystem>
#include <functional>
#include <string_view>
#include <vector>

namespace mhf::mhfu {

// The steps make_game_code reports, in their order.
[[nodiscard]] std::vector<psp::setup::SetupStep> game_code_steps();

// Whether `file` is whole, this version's, and made from this disc and this executable.elf. Reads all of it, runs nothing; the
// loader (load_game_module) then takes what was read. Whether the image still holds the same code overlays it cannot tell:
// make_game_code() can, so call that for every image that is not the one of the last time (known_disc).
[[nodiscard]] bool game_code_ready(std::string_view disc_id, const std::filesystem::path &file, const std::filesystem::path &executable);

// Makes it: reads the overlays from the image, recompiles, writes the file whole or not at all. A file that is there and was made
// from the same overlays, code and data, stays as it is, and only the first step is reported. `executable`: the file
// keep_executable() wrote from `disc`. Takes some 250 MB of memory and some seconds; call it on a thread with 1 MB of stack.
// More than 8 threads gain nothing.
[[nodiscard]] psp::setup::SetupError make_game_code(const std::filesystem::path &image, const psp::setup::PreparedDisc &disc,
                                                    const std::filesystem::path &executable, const std::filesystem::path &file, unsigned threads,
                                                    const psp::setup::Control &control = {});

// The same with the overlays from `source`, for tests.
using OverlaySink = std::function<bool(ExtractedOverlay &&)>;
using OverlaySource = std::function<psp::setup::SetupError(const OverlaySink &)>;
[[nodiscard]] psp::setup::SetupError make_game_code_from(const OverlaySource &source, const psp::setup::PreparedDisc &disc,
                                                         const std::filesystem::path &executable, const std::filesystem::path &file, unsigned threads,
                                                         const psp::setup::Control &control = {});

} // namespace mhf::mhfu
