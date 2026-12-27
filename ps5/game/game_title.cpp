// SPDX-License-Identifier: GPL-3.0-or-later
// The game title: MHForever's Freedom Unite program (games/mhfu/host/main.cpp, its main renamed to mhf_game_main by
// ps5/game/CMakeLists.txt) started the way the launcher starts it on a PC. The player's own files are on the console,
// never in the package: /data/mhforever/games/<DISC_ID>/image.iso and executable.elf (prepared by MHForever's installer
// on a PC from the player's disc image), the saves in /data/mhforever/memstick.
// The settings chosen in the game's menu are kept in /data/mhforever/game_controls.txt (saved_settings.cpp).
// Extra arguments, one per line, come from /data/mhforever/args.txt (diagnosis without a rebuild: --software for the
// CPU renderer, --scale N, --trace, --dump-frames <dir>, --seconds N, --fps N, --logic-fps N, ...). The GPU renderer is
// MHForever's Vulkan one; without --fps or --logic-fps in args.txt, --fps 120.
#include "../../mhforever/platforms/psp/gpu/backend.hpp"
#include "game_files.hpp"
#include "mhf/psp/abi.hpp"
#include "saved_settings.hpp"
#include "tile_icon.hpp"
#include "title_log.hpp"
#include "vk_present.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

int mhf_game_main(int argc, char **argv); // games/mhfu/host/main.cpp

namespace mhf::psp::generated {
std::span<const Program *const> mhfu_programs(); // the game's code in this package, the main program first
}

extern "C" void ps5_crash_set_step(const char *step);
extern "C" void ps5_notify(const char *message); // shell/main.c: a notification on the console's screen
extern "C" void ps5_heapinfo(char *buf, size_t len); // shell/main.c: the platform heap's size and peak

using mhf::ps5::tlog;

extern "C" void wsi_videoout_present_late(uint64_t ns); // PS5_Mesa, wsi_common_videoout.c
extern "C" uint64_t wsi_videoout_period(void);

void mhf_profile_start(const char *data_dir);

#ifndef MHF_DISC_ID
#error "MHF_DISC_ID must name the release this program was recompiled from"
#endif

// Cores for the drawing threads: the console has eight, each of two threads, and the system puts ours anywhere. Two busy ones on
// one core take nearly twice as long each. MHF_PIN=1: each drawing thread keeps a core of its own (both its halves); 2: and
// their helpers the cores left over. Each tries once; where the system refuses, it stays as it was.
extern "C" int cpuset_getaffinity(int level, int which, int64_t id, size_t size, void *mask);
extern "C" int cpuset_setaffinity(int level, int which, int64_t id, size_t size, const void *mask);
static void pin_work_thread(mhf::psp::gpu::WorkThread kind) {
    constexpr int kLevelWhich = 3, kWhichThread = 1;
    static const int mode = std::getenv("MHF_PIN") != nullptr ? std::atoi(std::getenv("MHF_PIN")) : 0;
    static std::atomic<unsigned> drawing{0};
    const bool draws = kind == mhf::psp::gpu::WorkThread::Drawing;
    uint64_t allowed[2]{}, mask[2]{};
    const int asked = cpuset_getaffinity(kLevelWhich, kWhichThread, -1, sizeof allowed, allowed);
    if (mode == 0 || (!draws && mode < 2)) {
        if (draws) tlog("info drawing thread: cores %llx (%d), not given its own", static_cast<unsigned long long>(allowed[0]), asked);
        return;
    }
    if (draws) mask[0] = 3ull << (2 * (drawing.fetch_add(1) % 4)) & allowed[0];
    else mask[0] = allowed[0] & ~0xFFull;
    const int set = mask[0] != 0 ? cpuset_setaffinity(kLevelWhich, kWhichThread, -1, sizeof mask, mask) : -2;
    tlog("info %s thread: of cores %llx given %llx (%d, %d)", draws ? "drawing" : "helper", static_cast<unsigned long long>(allowed[0]), static_cast<unsigned long long>(mask[0]), asked, set);
}

extern "C" int mhf_title_main(const char *data_dir, const char *title_dir) {
    // The log also goes over UDP to the machine named in /data/mhforever/log_host.txt (one IPv4 address, written by
    // ps5/tools/ps5run.py for each run): no address is built into the package, and a new one needs no rebuild.
    std::string log_host;
    if (std::ifstream f(std::string(data_dir) + "/log_host.txt"); f) std::getline(f, log_host);
    while (!log_host.empty() && (log_host.back() == '\r' || log_host.back() == ' ')) log_host.pop_back();
    const bool piped = mhf::ps5::title_log_init(log_host.c_str());
    tlog("MHF-PS5 game title, build %s, disc %s", MHF_BUILD_ID, MHF_DISC_ID);
    tlog("info title dir %s, data dir %s, stdio piped %d", title_dir, data_dir, piped);

    // The runtime finds its fonts next to the program (runtime.cpp, executable_directory): here, the title's folder.
    const std::string app = std::string(title_dir) + "/testdata";
    setenv("MHF_APP_DIR", app.c_str(), 1);

    const std::filesystem::path data(data_dir);
    // The Vulkan renderer keeps the pipelines it compiled (RADV takes long for each one on the console).
    setenv("MHF_VK_PIPELINE_CACHE", (data / "vk_pipelines.bin").c_str(), 1);
    // Where the drawing thread's time goes (waits, acquire, present), every 5 seconds: the console's driver is not the PC's.
    setenv("MHF_VK_TIMES", "1", 1);
    // Not MHF_INTERP_LOG by default: it times every drawing command, and a clock read is a system call on the console
    // (profiled 2026-12-11: three quarters of the drawing thread). env.txt can still set it for one run.
    // Diagnosis without a rebuild: /data/mhforever/env.txt, KEY=VALUE per line, sets environment variables for one run
    // (ps5/tools/ps5run.py --env writes it and removes it afterwards).
    if (std::ifstream env(data / "env.txt"); env) {
        for (std::string line; std::getline(env, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            const auto eq = line.find('=');
            if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
            setenv(line.substr(0, eq).c_str(), line.substr(eq + 1).c_str(), 1);
            tlog("env %s", line.c_str());
        }
    }
    mhf::psp::vk::present_late_hook = wsi_videoout_present_late; // pictures show evenly, also those drawn late
    mhf::psp::vk::display_period_hook = wsi_videoout_period; // split screen: one picture for each the display shows
    mhf::psp::gpu::work_thread_started = pin_work_thread;
    mhf_profile_start(data.c_str()); // MHF_PROFILE=1 (env.txt): profiler.cpp
    const auto game = data / "games" / MHF_DISC_ID;
    const auto iso = game / "image.iso", exe = game / "executable.elf";
    const auto stick = data / "memstick";
    std::error_code ec;
    std::filesystem::create_directories(stick, ec);
    for (const auto &f : {iso, exe}) {
        const auto size = std::filesystem::file_size(f, ec);
        if (ec) {
            tlog("FAIL missing %s (%s): copy your prepared files there (ps5/tools/push-game.sh)", f.string().c_str(),
                 ec.message().c_str());
            // Without it the title would just close: say on the screen what is missing and where it belongs.
            const std::string note = "MHF-PS5: " + f.filename().string() + " is missing in " + game.string() +
                                     " (prepare it on a PC with MHForever's installer, see the README)";
            ps5_notify(note.c_str());
            mhf::ps5::title_log_flush();
            return 2;
        }
        tlog("info %s: %llu bytes", f.string().c_str(), static_cast<unsigned long long>(size));
    }
    // Damaged, cut short or from another game: say so on the screen (game_files.hpp).
    const auto check = mhf::ps5::check_game_files(iso, exe, MHF_DISC_ID, mhf::psp::generated::mhfu_programs()[0]->entry);
    if (!check.note.empty()) {
        tlog("%s game files: %s", check.playable ? "WARN" : "FAIL", check.detail.c_str());
        ps5_notify(check.note.c_str());
        if (!check.playable) {
            mhf::ps5::title_log_flush();
            return 2;
        }
    }
    // The tile's icon from the player's disc in place of the package's neutral one (tile_icon.hpp): written only when it
    // changes, so an update of the app (which brings the package's icon back) is followed by the disc's again.
    {
        std::string note;
        const bool wrote = mhf::ps5::update_tile_icon(iso, std::filesystem::path(title_dir) / "sce_sys" / "icon0.png", note);
        tlog("info tile icon %s: %s", wrote ? "written" : "unchanged", note.c_str());
    }

    // The PS5 has no OpenGL: MHForever's Vulkan renderer draws (OpenGL is the default elsewhere).
    std::vector<std::string> args = {"mhfu", "--iso", iso.string(), "--exe", exe.string(), "--memstick", stick.string(),
                                     "--window", "--renderer", "vulkan", "--language", "en",
                                     // Saves per console user (split screen); the owner keeps the memstick above.
                                     "--profiles", (data / "users").string(),
                                     // One player in the whole picture; another console user joins with Cross.
                                     "--drop-in",
                                     // The in-game menu is on the touchpad, which nothing on screen tells.
                                     "--start-hint", "Touchpad: menu",
                                     "--start-hint-detail", "Press the right side of the touchpad for settings and more.",
                                     // No launcher: the menu's Online tab chooses the ad hoc server (or Off).
                                     "--online-menu"};
    // What the player chose in the game's menu last time (the launcher's job on a PC), and where the menu saves it.
    const auto settings = data / "game_controls.txt";
    { // without the file too: what is on by default
        std::ifstream saved(settings);
        const std::vector<std::string> chosen = mhf::ps5::saved_settings_args(saved);
        tlog("info %zu arguments from the settings saved in the game's menu", chosen.size());
        args.insert(args.end(), chosen.begin(), chosen.end());
    }
    // A texture pack in textures/<disc> (PPSSPP's TEXTURES/<disc> layout, textures.ini at its top): the menu's
    // "Texture pack" switch then turns it off and on while playing; renaming the folder leaves it out for good.
    if (const auto pack = data / "textures" / MHF_DISC_ID; std::filesystem::is_directory(pack, ec)) {
        tlog("info texture pack %s", pack.string().c_str());
        args.insert(args.end(), {"--texture-pack", pack.string()});
    }
    args.insert(args.end(), {"--controls-file", settings.string()});
    if (std::ifstream extra(data / "args.txt"); extra) { // after the saved settings: it wins
        for (std::string line; std::getline(extra, line);) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (!line.empty() && line[0] != '#') args.push_back(line);
        }
    }
    // Smooth by default: the game's logic stays at 30 fps (as on the PSP and online), the renderer draws in-between
    // pictures up to 120 a second (MHForever's frame interpolation). args.txt may choose another --fps, or the
    // experimental --logic-fps (offline only), which then runs alone.
    bool chosen = false;
    for (const auto &a : args) chosen = chosen || a == "--fps" || a == "--logic-fps";
    if (!chosen) {
        args.push_back("--fps");
        args.push_back("120");
    }
    std::string joined;
    for (const auto &a : args) (joined += a) += ' ';
    tlog("args %s", joined.c_str());

    std::vector<char *> argv;
    for (auto &a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    // Memory once a minute (MHF_MEMLOG=0 turns it off, MHF_MEMLOG=<seconds> from 2 on does it that often): a heap that
    // keeps growing over an hour shows in the log.
    const char *memlog = std::getenv("MHF_MEMLOG");
    const int every = memlog == nullptr ? 1 : std::atoi(memlog);
    if (memlog == nullptr || memlog[0] != '0') {
        std::thread([every] {
            for (int n = 1;; ++n) {
                std::this_thread::sleep_for(every > 1 ? std::chrono::seconds(every) : std::chrono::seconds(60));
                char line[200];
                ps5_heapinfo(line, sizeof line);
                if (every > 1) tlog("mem %d s: %s", n * every, line);
                else tlog("mem %d min: %s", n, line);
            }
        }).detach();
    }
    ps5_crash_set_step("game");
    const int code = mhf_game_main(static_cast<int>(args.size()), argv.data());
    tlog("==== game ended: %d", code);
    mhf::ps5::title_log_flush();
    return code;
}
