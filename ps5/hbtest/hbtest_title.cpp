// SPDX-License-Identifier: GPL-3.0-or-later
// MHForever-PS5 homebrew title (T3): MHForever's own PSP test programs on the console (see hb_runner.hpp). First every
// program headless, recompiled and interpreted; then motiontest a few times and getest through MHForever's frontend, so
// the software renderer's pictures reach the TV through the PS5 host.
#include "hb_runner.hpp"
#include "title_log.hpp"

#include "psp_frontend.hpp"

#include <cfloat>
#include <string>

extern "C" void ps5_crash_set_step(const char *step);

using mhf::ps5::tlog;

extern "C" int mhf_title_main(const char *data_dir, const char *title_dir) {
    const bool piped = mhf::ps5::title_log_init(MHF_LOG_HOST);
    tlog("MHForever-PS5 homebrew tests T3, build %s", MHF_BUILD_ID);
    tlog("info title dir %s, data dir %s, stdio piped %d", title_dir, data_dir, piped);

    mhf::ps5::HbConfig c;
    c.elf_dir = std::string(title_dir) + "/testdata";
    c.font_dir = c.elf_dir;
    c.scratch_dir = std::string(data_dir) + "/hbtest";
    c.log = [](const std::string &line) {
        ps5_crash_set_step(line.c_str());
        tlog("%s", line.c_str());
    };
    c.open_frontend = [](mhf::psp::Frontend &f) {
        tlog("frontend: opening (software renderer, PS5 host)");
        return f.open("MHForever homebrew tests", false, 2, /*gpu*/ false, 1);
    };
    c.shown_repeats = 5;
    const int failures = mhf::ps5::run_homebrew_tests(c);
    tlog("==== homebrew tests T3 done: %d failure(s)", failures);
    mhf::ps5::title_log_flush();
    return failures;
}
