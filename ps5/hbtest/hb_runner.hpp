#pragma once
// SPDX-License-Identifier: GPL-3.0-or-later
// Runs MHForever's own PSP test programs (mhforever/homebrew, recompiled by the PC build) in one process, as ctest runs
// them: each recompiled and then by the interpreter alone, output checked against the same expectation. Then a few runs
// through MHForever's frontend, so the picture goes through the host. Shared by the PS5 title (T3) and a PC check.

#include <filesystem>
#include <functional>
#include <string>

namespace mhf::psp {
class Frontend;
}

namespace mhf::ps5 {

struct HbConfig {
    std::filesystem::path elf_dir;     // <name>.elf for every program
    std::filesystem::path font_dir;    // LiberationSans-Regular.ttf, NotoSansJP-Regular.otf
    std::filesystem::path scratch_dir; // memory sticks and captured output
    std::function<void(const std::string &)> log;
    // Opens the frontend for the shown runs (false: no picture; those runs are skipped).
    std::function<bool(psp::Frontend &)> open_frontend;
    int shown_repeats = 5; // motiontest shown this many times in a row
};

// Returns the number of failed runs.
int run_homebrew_tests(const HbConfig &config);

} // namespace mhf::ps5
