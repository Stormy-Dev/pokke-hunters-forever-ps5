// SPDX-License-Identifier: GPL-3.0-or-later
#include "hb_runner.hpp"

#include "mhf/psp/generated.hpp"
#include "mhf/psp/runtime.hpp"
#include "psp_frontend.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <regex>
#include <sstream>

// hb_programs.inc: MHF_HB(name, "expected output regex") for every program the build recompiled.
#define MHF_HB(name, expect)                                                                                           \
    namespace mhf::psp::generated {                                                                                    \
    const Program &hb_##name##_program();                                                                              \
    }
#include "hb_programs.inc"
#undef MHF_HB

namespace mhf::ps5 {

namespace {

struct Entry {
    const char *name;
    const psp::Program &(*program)();
    const char *expect;
};

const Entry kPrograms[] = {
#define MHF_HB(name, expect) {#name, &psp::generated::hb_##name##_program, expect},
#include "hb_programs.inc"
#undef MHF_HB
};

struct Outcome {
    int code = -1;
    std::string output;
    std::string error;
    double ms = 0;
};

// One run with the program's stdout captured into a file (the guest's printf writes to the C `stdout`).
Outcome run_one(const HbConfig &c, const Entry &e, bool interpret, psp::Frontend *frontend, int index) {
    Outcome o;
    c.log(std::string("run ") + e.name + (interpret ? " interpreted" : "") + (frontend ? " shown" : ""));
    const auto stick = c.scratch_dir / e.name / "memstick";
    std::error_code ec;
    std::filesystem::create_directories(stick, ec);
    const auto capture = c.scratch_dir / e.name / ("out" + std::to_string(index) + ".txt");
    FILE *file = std::fopen(capture.string().c_str(), "w+");
    if (!file) {
        o.error = "cannot open " + capture.string();
        return o;
    }
    if (interpret) {
        setenv("MHF_INTERPRET_ONLY", "1", 1);
    } else {
        unsetenv("MHF_INTERPRET_ONLY");
    }
    std::fflush(stdout);
    FILE *saved = stdout;
    stdout = file;
    const auto t0 = std::chrono::steady_clock::now();
    try {
        psp::RuntimeOptions options;
        options.memstick_root = stick;
        options.font_directory = c.font_dir;
        psp::Runtime runtime{options};
        runtime.load_elf(c.elf_dir / (std::string(e.name) + ".elf"));
        if (frontend) frontend->attach(runtime);
        const std::string boot = std::string("ms0:/PSP/GAME/hb_") + e.name + "/EBOOT.PBP";
        o.code = runtime.run(e.program(), boot);
    } catch (const std::exception &ex) {
        o.error = ex.what();
    }
    o.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    std::fflush(stdout);
    stdout = saved;
    unsetenv("MHF_INTERPRET_ONLY");
    std::rewind(file);
    std::ostringstream text;
    char buf[4096];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, file)) > 0;) text.write(buf, static_cast<std::streamsize>(n));
    std::fclose(file);
    o.output = text.str();
    return o;
}

bool check(const HbConfig &c, const Entry &e, const char *mode, const Outcome &o) {
    const bool matched = std::regex_search(o.output, std::regex(e.expect));
    const bool ok = o.error.empty() && matched;
    char line[256];
    std::snprintf(line, sizeof line, "%s homebrew %s (%s): exit %d, %.0f ms%s%s", ok ? "PASS" : "FAIL", e.name, mode, o.code,
                  o.ms, o.error.empty() ? "" : ", error: ", o.error.c_str());
    c.log(line);
    if (!ok) {
        // The program's own lines tell which check failed.
        std::istringstream lines(o.output);
        std::string l;
        int shown = 0;
        while (std::getline(lines, l) && shown < 40) {
            c.log("    > " + l);
            ++shown;
        }
    }
    return ok;
}

const Entry *find(const char *name) {
    for (const auto &e : kPrograms) {
        if (std::string(e.name) == name) return &e;
    }
    return nullptr;
}

} // namespace

int run_homebrew_tests(const HbConfig &c) {
    int failures = 0;
    int index = 0;
    for (const auto &e : kPrograms) {
        for (const bool interpret : {false, true}) {
            const Outcome o = run_one(c, e, interpret, nullptr, index++);
            if (!check(c, e, interpret ? "interpreted" : "recompiled", o)) ++failures;
        }
    }

    // Through the frontend: the software renderer's pictures shown by the host.
    if (!c.open_frontend) return failures;
    psp::Frontend frontend;
    if (!c.open_frontend(frontend)) {
        c.log("FAIL frontend: could not open");
        return failures + 1;
    }
    if (const Entry *motion = find("motiontest")) {
        for (int i = 0; i < c.shown_repeats; ++i) {
            const Outcome o = run_one(c, *motion, false, &frontend, index++);
            if (!check(c, *motion, "shown", o)) ++failures;
        }
    }
    if (const Entry *ge = find("getest")) {
        const Outcome o = run_one(c, *ge, false, &frontend, index++);
        if (!check(c, *ge, "shown", o)) ++failures;
    }
    return failures;
}

} // namespace mhf::ps5
