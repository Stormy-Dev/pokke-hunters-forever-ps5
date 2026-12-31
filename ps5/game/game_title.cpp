// SPDX-License-Identifier: GPL-3.0-or-later
// The game title: MHForever's Freedom Unite program (games/mhfu/host/main.cpp, its main renamed to mhf_game_main by
// ps5/game/CMakeLists.txt) started the way the launcher starts it on a PC. The player's own files are on the console,
// never in the package: the disc image wherever they put it (setup/setup_flow.hpp finds it), what is made from it in
// /data/mhforever/games/<DISC_ID>/, the saves in /data/mhforever/memstick.
// The settings chosen in the game's menu are kept in /data/mhforever/game_controls.txt (saved_settings.cpp).
// Extra arguments, one per line, come from /data/mhforever/args.txt (diagnosis without a rebuild: --software for the
// CPU renderer, --scale N, --trace, --dump-frames <dir>, --seconds N, --fps N, --logic-fps N, ...). The GPU renderer is
// MHForever's Vulkan one; without --fps or --logic-fps in args.txt, --fps 120.
#include "../host/vk_presenter.hpp"
#include "../../mhforever/platforms/psp/gpu/backend.hpp"
#include "../host/pad_map.hpp"
#include "title_code.hpp"
#include "ps5_games.hpp"
#include "saved_settings.hpp"
#include "setup_demo.hpp"
#include "setup_flow.hpp"
#include "setup_screen.hpp"
#include "behind.hpp"
#include "sharp_textures.hpp"
#include "start_guard.hpp"
#include "tile_icon.hpp"
#include "tile_refresh.hpp"
#include "title_log.hpp"
#include "vk_present.hpp"
#if defined(MHF_WITH_GAME_MODULE)
#include "mhfu_region_data.hpp"
#include "module_programs.hpp"
#endif

#include <array>
#include <memory>
#include <atomic>
#include <chrono>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <new>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <pthread.h>

int mhf_game_main(int argc, char **argv); // games/mhfu/host/main.cpp

extern "C" void ps5_crash_set_step(const char *step);
extern "C" void ps5_notify(const char *message); // shell/main.c: a notification on the console's screen
extern "C" void ps5_meminfo(char *buf, size_t len);  // shell/main.c: the memory free, and the next
extern "C" void ps5_heapinfo(char *buf, size_t len); // shell/main.c: the platform heap's size and peak

using mhf::ps5::tlog;

extern "C" void wsi_videoout_present_late(uint64_t ns); // PS5_Mesa, wsi_common_videoout.c
extern "C" uint64_t wsi_videoout_period(void);

void mhf_profile_start(const char *data_dir);

// The setup's work runs beside the screen, on a thread with room: the console gives a thread 64 KiB when nobody asks for more.
class WorkThread {
public:
    explicit WorkThread(std::function<void()> work) : work_(std::move(work)) {
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes, 4u << 20);
        started_ = pthread_create(&thread_, &attributes, [](void *self) -> void * { return static_cast<WorkThread *>(self)->work_(), nullptr; }, this) == 0;
        pthread_attr_destroy(&attributes);
    }
    ~WorkThread() {
        if (started_) pthread_join(thread_, nullptr);
    }
    WorkThread(const WorkThread &) = delete;
    WorkThread &operator=(const WorkThread &) = delete;
    [[nodiscard]] bool started() const { return started_; }

private:
    std::function<void()> work_;
    pthread_t thread_{};
    bool started_{};
};

// Shows the setup screen while `work` runs. The display and the controller are free again when it returns.
static bool with_setup_screen(const std::string &app, const std::filesystem::path &data, const std::function<void(mhf::ps5::SetupModel &, mhf::ps5::SetupArtBox &)> &work) {
    mhf::ps5::SetupModel model(mhf::ps5::ps5_setup_language());
    mhf::ps5::SetupArtBox art;
    const WorkThread thread([&] { work(model, art); });
    if (!thread.started()) {
        tlog("FAIL setup: no thread for it");
        return false;
    }
    const auto display = mhf::ps5::ps5_setup_display();
    mhf::ps5::SetupWatch watch;
    watch.folder = data / "setup-shots";
    if (const char *every = std::getenv("MHF_SETUP_SHOTS"); every != nullptr) watch.every = std::max(std::atoi(every), 0);
    mhf::ps5::SetupPad pad = mhf::ps5::ps5_setup_pad();
    if (const char *alone = std::getenv("MHF_SETUP_ALONE"); alone != nullptr && alone[0] != 0 && alone[0] != '0') { // a run with nobody there: a button
        // every 3 seconds. 1: always Cross. Or one letter each: x Cross, o Circle, u up, d down, anything else nothing
        pad = [pad, script = std::string(alone), since = std::chrono::steady_clock::now(), presses = 0ll]() mutable {
            using namespace mhf::ps5::pad_bits;
            const long long due = (std::chrono::steady_clock::now() - since) / std::chrono::seconds(3);
            if (due <= presses) return pad() & ~kCross;
            presses = due;
            const std::size_t at = static_cast<std::size_t>(due - 1);
            const char button = script == "1" ? 'x' : at < script.size() ? script[at] : '.';
            return button == 'x' ? kCross : button == 'o' ? kCircle : button == 'u' ? kUp : button == 'd' ? kDown : pad() & ~kCross;
        };
    }
    const bool finished = mhf::ps5::run_setup_screen(model, art, *display, pad, app + "/fonts", [](const std::string &text) { ps5_notify(text.c_str()); }, &watch);
    tlog("info setup screen: %d pictures, first after %.0f ms, then every %.1f ms (longest %.1f), drawing %.1f ms (longest %.1f), %d buttons pressed, %d shots",
         watch.pictures, watch.first_ms, watch.mean_ms, watch.longest_ms, watch.draw_mean_ms, watch.draw_longest_ms, watch.presses, watch.shots);
    tlog("info setup shown: %s", watch.pages.c_str());
    return finished;
}

// L1 held while the app starts. The controller is not always there at once.
static bool disc_choice_wanted() {
    const auto pad = mhf::ps5::ps5_setup_pad();
    for (int i = 0; i < 20; ++i) {
        if (mhf::ps5::wants_disc_choice(pad())) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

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
    tlog("MHF-PS5 game title, build %s", MHF_BUILD_ID);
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
    // MHF_SETUP_DEMO=1 (env.txt): the setup screen with made-up progress, then the game as always. It shows whether the
    // display and the controller go over from the one to the other.
    if (const char *demo = std::getenv("MHF_SETUP_DEMO"); demo != nullptr && demo[0] == '1') {
        ps5_crash_set_step("setup demo");
        const bool finished = with_setup_screen(app, data, [](mhf::ps5::SetupModel &model, mhf::ps5::SetupArtBox &) {
            mhf::ps5::run_setup_demo(model, [](double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); });
        });
        tlog("info setup demo %s", finished ? "finished" : "closed by the player");
    }
    mhf::psp::vk::present_late_hook = wsi_videoout_present_late; // pictures show evenly, also those drawn late
    mhf::psp::vk::display_period_hook = wsi_videoout_period; // split screen: one picture for each the display shows
    mhf::psp::gpu::work_thread_started = pin_work_thread;
    mhf_profile_start(data.c_str()); // MHF_PROFILE=1 (env.txt): profiler.cpp
    // The player's files: the usual start needs no screen, everything else is asked and shown on it (setup/setup_flow.hpp).
    // For env.txt: MHF_SETUP=1: as at the first start, everything found and checked again. MHF_SETUP_PLACES=1: the log says how much lies
    // in each place searched. MHF_SETUP_SHOTS=n: every nth picture of the screen, made smaller, in setup-shots/ of the data folder. MHF_SETUP_ALONE=1: questions get the answer that is selected.
    ps5_crash_set_step("setup");
    const auto setup_started = std::chrono::steady_clock::now();
    const char *asked = std::getenv("MHF_DISC"), *afresh = std::getenv("MHF_SETUP");
    mhf::ps5::SetupOptions options;
    options.hdr = [] { // the setup's picture opens next to the search: its driver knows
        for (int i = 0; i < 300 && mhf::ps5::display_takes_hdr < 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return mhf::ps5::display_takes_hdr == 1;
    };
    options.data = data;
    options.package_data = std::filesystem::path(title_dir) / "GameData";
    options.discs.assign(std::begin(mhf::ps5::kGames), std::end(mhf::ps5::kGames));
    options.asked = asked != nullptr ? asked : "";
    options.afresh = afresh != nullptr && afresh[0] == '1';
    const char *places = std::getenv("MHF_SETUP_PLACES");
    options.count_places = places != nullptr && places[0] == '1';
    options.drives = mhf::ps5::ps5_setup_drives;
    options.log = [](const std::string &line) { tlog("info %s", line.c_str()); };
    // The tile has the app's own icon, or the game's original one from the player's texture pack when they ticked that in the setup. Looked
    // at in every start: the choice, the pack, or with an update of the app the icon in its folder may be another.
    options.pack_has_icon = mhf::ps5::pack_has_icon;
    bool tile_done = false;
    options.tile = [&](const mhf::ps5::ReadyGame &game) {
        if (tile_done) return false; // the setup goes round twice when the game's code has to be made again
        tile_done = true;
        const std::filesystem::path folder(title_dir);
        mhf::ps5::TilePlaces places{folder.filename().string(), folder, data};
        const char *again = std::getenv("MHF_TILE_REGISTER"); // for env.txt: 1 = the helper may take the app off the home screen and add it again
        places.may_register = again != nullptr && again[0] == '1';
        if (game.original_icon && game.textures.empty()) tlog("info tile: the original icon needs the texture pack, which is not used now");
        return mhf::ps5::refresh_tile(places, game.original_icon ? game.textures : std::filesystem::path(), game.disc, options.log);
    };
    // Without a texture pack of the player's own the disc's textures can be sharpened on the console, once (ps5/textures).
    // In two strengths, by SharpStrength.
    std::array<std::unique_ptr<mhf::ps5::SharpTextures>, 2> sharp;
    for (std::size_t i = 0; i < sharp.size(); ++i) {
        sharp[i] = mhf::ps5::sharp_textures(static_cast<mhf::ps5::SharpStrength>(i), app + "/fonts/model/pbrify-v3.bin", options.log);
        options.sharp[i] = sharp[i].get();
    }
    const auto game_code = mhf::ps5::game_code();
    tlog("info the game's code: %s", mhf::ps5::game_code_name());
    mhf::ps5::ReadyGame ready;
    const auto no_memory = [] {
        ps5_notify("Pokke Hunters Forever: there is not enough free memory. Close the app, restart the console and try again.");
        mhf::ps5::title_log_flush();
        return 2;
    };
    const auto log_memory = [](const char *when) {
        char line[400];
        ps5_meminfo(line, sizeof line);
        tlog("info memory %s: %s", when, line);
    };
    log_memory("before the setup");
    // Twice at most: code this app made that does not load is thrown away and made again, once.
    try {
        for (bool again = false;; again = true) {
            ps5_crash_set_step("setup");
            {
                mhf::ps5::SetupFlow flow(options, *game_code);
                const bool choose = !again && disc_choice_wanted();
                std::optional<mhf::ps5::ReadyGame> quick;
                if (!choose) quick = flow.quick();
                if (quick) {
                    ready = *quick;
                    options.tile(ready);
                } else {
                    bool done = false;
                    const bool finished = with_setup_screen(app, data, [&](mhf::ps5::SetupModel &model, mhf::ps5::SetupArtBox &art) { done = flow.run(model, art, choose, ready); });
                    if (!finished || !done) {
                        tlog("==== closed by the player during the setup");
                        mhf::ps5::title_log_flush();
                        return 0;
                    }
                }
                tlog("info setup done in %lld ms%s", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - setup_started).count()),
                     quick ? ", without the screen" : "");
            }
            log_memory("after the setup");
            tlog("info disc %s", ready.disc.c_str());
            if (game_code->can_be_made_again()) mhf::ps5::start_begins(ready.folder); // from here on its code is in use
#if defined(MHF_WITH_GAME_MODULE)
            ps5_crash_set_step("game code");
            const auto started = std::chrono::steady_clock::now();
#if defined(MHF_REGION_DISCS)
            // Before anything reads region data (mhforever/docs/24-game-module.md). It fails only when kGames has a disc the region data has not.
            const bool known = mhf::psp::generated::mhfu_region_data::choose_disc(ready.disc);
#else
            const bool known = true;
#endif
            const auto loaded = known ? mhf::mhfu::load_game_module(mhf::ps5::title_code_file(ready.folder, ready.disc), ready.executable)
                                      : mhf::psp::module::Result{mhf::psp::module::Problem::System, "no region data for this disc"};
            if (!loaded) {
                tlog("FAIL game code: %s", loaded.message.c_str());
                using mhf::psp::module::Problem;
                if (loaded.problem == Problem::System) mhf::ps5::start_is_good(ready.folder); // nothing is wrong with the code: made again it would fail the same
                if (loaded.message.find("memory") != std::string::npos) return no_memory();
                if (loaded.problem != Problem::System && !again && game_code->can_be_made_again()) {
                    game_code->forget(ready.folder);
                    options.afresh = false;
                    continue;
                }
                ps5_notify("Pokke Hunters Forever: the game could not be loaded. Restart the console and try again.");
                mhf::ps5::title_log_flush();
                return 2;
            }
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
            tlog("info game code loaded in %lld ms, %zu programs", static_cast<long long>(took), mhf::psp::module::game_programs().size());
            log_memory("with the game code");
#endif
            break;
        }
    } catch (const std::bad_alloc &) {
        tlog("FAIL game code: out of memory");
        if (!ready.folder.empty()) mhf::ps5::start_is_good(ready.folder); // not the code's fault
        return no_memory();
    }
    const std::string &disc = ready.disc;
    const auto iso = ready.image, exe = ready.executable;
    const auto stick = data / "memstick";
    std::error_code ec;
    std::filesystem::create_directories(stick, ec);
    ps5_crash_set_step("game files");
    if (ready.textures_gone) ps5_notify("Pokke Hunters Forever: your texture pack is not there, the game starts without it.");
    if (ready.textures_problem != mhf::psp::setup::SetupErrorCode::none) {
        const auto text = mhf::ps5::setup_error_text(ready.textures_problem, mhf::ps5::ps5_setup_language());
        ps5_notify(("Pokke Hunters Forever: " + std::string(text.what) + " " + std::string(text.todo)).c_str());
    }
    // The PS5 has no OpenGL: MHForever's Vulkan renderer draws (OpenGL is the default elsewhere).
    std::vector<std::string> args = {"mhfu", "--iso", iso.string(), "--exe", exe.string(), "--memstick", stick.string(),
                                     "--window", "--renderer", "vulkan", "--language", "en",
                                     // 4K: eight times the PSP's 480x272 (--scale in args.txt chooses another).
                                     "--scale", "8",
                                     // Saves per console user (split screen); the owner keeps the memstick above.
                                     "--profiles", (data / "users").string(),
                                     // One player in the whole picture; another console user joins with Cross.
                                     "--drop-in",
                                     // The game's Data Install without anybody making it: its files come from the disc image
                                     // (--no-data-install-from-disc in args.txt turns it off).
                                     "--data-install-from-disc", "--hide-download",
                                     // The in-game menu is on the touchpad, which nothing on screen tells.
                                     "--start-hint", "Touchpad: menu",
                                     "--start-hint-detail", "Press the right side of the touchpad for settings and more.",
                                     // No launcher: the menu's Online tab chooses the ad hoc server (or Off).
                                     "--online-menu",
                                     // And its Video section starts with whole looks: Enhanced (what a new player has), Classic HD, Original.
                                     "--graphics-presets"};
    // What the player chose in the game's menu last time (the launcher's job on a PC), and where the menu saves it.
    const auto settings = data / "game_controls.txt";
    const auto keep_settings = [&](const std::string &kept) {
        const auto fresh = data / "game_controls.txt.new"; // never half a file
        bool whole = false;
        {
            std::ofstream out(fresh, std::ios::binary);
            out << kept;
            out.close();
            whole = !out.fail();
        }
        if (whole) std::filesystem::rename(fresh, settings, ec);
        else std::filesystem::remove(fresh, ec);
    };
    if (ready.hdr) {
        std::ifstream saved(settings, std::ios::binary); // may be missing: the first start
        const std::string kept = mhf::ps5::with_hdr_choice(saved, *ready.hdr);
        saved.close();
        keep_settings(kept);
    }
    if (ready.textures_asked) { // what was chosen before the game counts, also over the menu
        std::ifstream saved(settings, std::ios::binary);
        if (saved) {
            const std::string kept = mhf::ps5::without_texture_choice(saved);
            saved.close();
            keep_settings(kept);
        }
    }
    { // without the file too: what is on by default
        std::ifstream saved(settings);
        const std::vector<std::string> chosen = mhf::ps5::saved_settings_args(saved);
        tlog("info %zu arguments from the settings saved in the game's menu", chosen.size());
        args.insert(args.end(), chosen.begin(), chosen.end());
    }
    // The texture pack (PPSSPP's layout, textures.ini at its top) is read where the player put it; the menu's "Texture pack"
    // switch turns it off and on while playing.
    // The menu always has the sharpened ones, made or not (SharpBehind), and the player's own when there are any; it starts with what it was left at.
    constexpr std::array<const char *, 2> kSharpNames{"AI detailed", "AI soft"};
    std::vector<mhf::ps5::PackChoice> packs;
    for (std::size_t i = 0; i < ready.sharp.size(); ++i) {
        if (!ready.sharp[i].file.empty()) packs.push_back({kSharpNames[i], ready.sharp[i].file.string(), ready.sharp[i].made});
    }
    if (!packs.empty()) {
        if (!ready.pack.empty()) packs.push_back({"Texture pack", ready.pack.string(), true});
        std::ifstream saved(settings);
        std::string used = mhf::ps5::saved_texture_pack(saved);
        if (used == "AI sharpened") used = kSharpNames[static_cast<std::size_t>(mhf::ps5::unnamed_strength(ready.folder))]; // up to version 1.1.2
        const auto more = mhf::ps5::texture_pack_args(packs, used, ready.textures.string());
        args.insert(args.end(), more.begin(), more.end());
    } else if (!ready.textures.empty()) {
        args.insert(args.end(), {"--texture-pack", ready.textures.string()});
    }
    args.insert(args.end(), {"--controls-file", settings.string()});
    // Smooth by default: the game's logic stays at 30 fps (as on the PSP and online), the renderer draws in-between
    // pictures up to 120 a second (MHForever's frame interpolation). args.txt may choose another --fps, or the
    // experimental --logic-fps (offline only), which then runs alone. args.txt comes after the saved settings: it wins.
    std::ifstream extra(data / "args.txt");
    mhf::ps5::add_extra_args(args, extra);
    std::string joined;
    for (std::size_t i = 0; i < args.size(); ++i) { // not what the player's own files are called
        const bool theirs = i > 0 && (args[i - 1] == "--iso" || args[i - 1] == "--texture-pack" || args[i - 1] == "--other-texture-pack");
        (joined += theirs ? "(the player's)" : args[i]) += ' ';
    }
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
    if (game_code->can_be_made_again()) { // code that is wrong shows it at the start: past that the start counts as good
        std::thread([folder = ready.folder] {
            std::this_thread::sleep_for(std::chrono::seconds(20));
            mhf::ps5::start_is_good(folder);
        }).detach();
    }
    std::array<std::unique_ptr<mhf::ps5::SharpBehind>, 2> behind; // the game's menu offers to make them while it plays, or at the next start
    for (std::size_t i = 0, place = 0; i < sharp.size(); ++i) {
        if (sharp[i] == nullptr) continue;
        const auto strength = static_cast<mhf::ps5::SharpStrength>(i);
        const auto wish = [&, strength](mhf::ps5::SharpWish w) {
            if (!mhf::ps5::remember_sharp_wish(data, disc, ready.pack, strength, w)) tlog("info setup.txt could not be written");
        };
        behind[i] = std::make_unique<mhf::ps5::SharpBehind>(*sharp[i], ready, strength, wish, options.log);
        mhf::psp::textures::making(place++) = &behind[i]->making(); // the same places as the packs above
        if (ready.sharp[i].behind) behind[i]->start(20);
    }
    ps5_crash_set_step("game");
    const int code = mhf_game_main(static_cast<int>(args.size()), argv.data());
    if (code == 0 && game_code->can_be_made_again()) mhf::ps5::start_is_good(ready.folder);
    // Not while the console takes the app down.
    for (std::size_t i = 0; i < mhf::psp::textures::kMostPacks; ++i) mhf::psp::textures::making(i) = nullptr;
    for (auto &one : behind) one.reset();
    tlog("==== game ended: %d", code);
    mhf::ps5::title_log_flush();
    return code;
}
