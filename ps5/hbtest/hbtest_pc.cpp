// SPDX-License-Identifier: GPL-3.0-or-later
// The homebrew runner on the PC (see hb_runner.hpp): the same runs as the PS5 title, with the SDL host.
#include "hb_runner.hpp"

#include "psp_frontend.hpp"

#include <cstdio>
#include <filesystem>

int main() {
    mhf::ps5::HbConfig c;
    c.elf_dir = MHF_HB_DATA;
    c.font_dir = MHF_HB_DATA;
    c.scratch_dir = std::filesystem::current_path() / "hbtest_scratch";
    c.log = [](const std::string &line) { std::fprintf(stderr, "%s\n", line.c_str()); };
    c.open_frontend = [](mhf::psp::Frontend &f) { return f.open("hbtest", false, 2, /*gpu*/ false, 1); };
    c.shown_repeats = 2;
    const int failures = mhf::ps5::run_homebrew_tests(c);
    std::fprintf(stderr, "==== hbtest: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
