// Freedom Unite host: runs the recompiled game against the player's own ISO (docs/06-mhfu-module.md).
//
// usage: mhfu --iso <image.iso> --exe <decrypted executable> [--trace] [--memstick <dir>]
//             [--window] [--auto-dialogs] [--dump-frames <dir> [--dump-every N] [--dump-from S]] [--seconds S] [--quiet-overlays]
//             [--input "<seconds>:<button>,..."] [--name <text>] [--software] [--renderer gl|vulkan] [--scale N] [--fullscreen]
//             [--texture-filter auto|linear|nearest] [--smaa] [--texture-pack <folder or ZIP file> [--texture-pack-off | --texture-pack-on] [--other-texture-pack <folder or ZIP file>]... [--texture-pack-name <name>]... [--use-texture-pack <name>] [--pack-mipmaps] [--anisotropy 1|2|4|8|16]] [--fps 30..180] [--fps-counter] [--logic-fps 30|60|120] [--hud-size 50-100] [--screen-display all|no-names|names-only|off] [--widescreen] [--true-weapon-values] [--fast-supply-box] [--village-draw-distance 100-400]
//             [--fast-transitions] [--smooth-music-changes] [--quest-return] [--key-quests] [--loadouts] [--weapon-tree | --weapon-tree-all]
//             [--hall-chat] [--hall-change-equipment] [--hall-felyne-meal]
//             [--damage-numbers] [--damage-only-mine] [--damage-style 0|1] [--damage-size N] [--damage-duration MS] [--damage-spread N]
//             [--sharpness-gauge] [--monster-health [--monster-health-numbers]] [--extract-wiki <file>]
//             [--smithy-browse [--smithy-layout]]
//             [--analog-camera [--analog-camera-turn-speed 50-200] [--analog-camera-tilt-speed 0-200]
//             [--analog-aim-speed 20-200]] [--mouse-camera [--mouse-camera-speed 25-300]]
//             [--gathering-indicators] [--auto-gathering-tools] [--hold-to-gather]
//             [--horn-songs [--horn-songs-place next-to-sheet|top-middle|under-names|bottom-left|custom:X,Y]]
//             [--projected-shadows [--no-whole-map-shadows] [--shadow-quality 0-2] [--shadow-darkness 0-100] [--no-ambient-occlusion]] [--fire original|enhanced]
//             [--music-volume 0-100] [--sfx-volume 0-100] [--font <font file>]
//             [--language en|fr|de|es|it|jp] [--skip-intro]
//             [--keymap "south=KeyK,east=KeyL,..."] [--padmap "south=south,left_shoulder=left_shoulder+left_trigger,..."]
//             [--controls-file <path>] [--online-menu] [--graphics-presets] (the in-game menu's Enhanced, Classic HD and Original; off by default)
//             [--actions "hunt.gather=KeyE|Mouse4,..."] (core/host/actions.hpp)
//             [--adhoc-server host[:port]] [--adhoc-nick <name>] [--adhoc-mac AA:BB:CC:DD:EE:FF] [--adhoc-room CODE]
//             [--players N [--memstick-pK <dir>] [--adhoc-nick-pK <name>] [--adhoc-mac-pK AA:BB:CC:DD:EE:FF] [--input-pK ...]]
//             (K 2-4; split screen, experimental: N 2-4 needs --window --renderer vulkan)
//             [--drop-in] (split screen as players join and leave while playing, up to --players N, 4 by default)
//             [--players-at-once] (measuring: every seat plays at once, without its controller)
//             [--profiles <dir>] (a save folder per player the host knows, profiles.hpp)
//             [--data-install-from-disc | --no-data-install-from-disc] (the game's Data Install without making it; off by default)
//             [--hide-download | --no-hide-download] (the game's menu without DOWNLOAD, whose server is gone; off by default)
// The executable supplies the initial data sections. The launcher's installer prepares it from the player's own disc image
// (launcher/native/install/); developer builds can also point --exe at a file that matches region.toml's dev_executable.

#include "../../shared/enhancements.hpp"
#include "../../shared/hall_chat.hpp"
#include "../../shared/sharpness_gauge.hpp"
#include "fight_bot.hpp"
#include "game_menu.hpp"
#include "gathering.hpp"
#include "gathering_game_art.hpp"
#include "graphics_presets.hpp"
#include "monster_health.hpp"
#include "players.hpp"
#include "boot_list.hpp"
#include "profiles.hpp"
#include "data_bin.hpp"
#include "key_quests.hpp"
#include "quest_return.hpp"
#include "wiki_extract.hpp"
#include "test_action.hpp"
#include "texture_images.hpp"
#include "texture_making.hpp"
#include "texture_pack.hpp"
#include "mhf/psp/abi.hpp"
#include "mhf/psp/achievements.hpp"
#include "mhf/psp/frame_dump.hpp"
#include "mhf/psp/generated.hpp"
#include "mhf/psp/host.hpp"
#include "mhf/psp/host_sha1.hpp"
#include "mhf/psp/runtime.hpp"
#include "iso9660.hpp"
#include "mhf/psp/late_flips.hpp"
#include "param_sfo.hpp"
#include "net/local_network.hpp"

#include "host/host.hpp"
#include "host/actions.hpp"
#include "host/keymap.hpp"
#include "host/padmap.hpp"

#if !__has_include("mhfu_region_data.hpp")
#error "mhfu_region_data.hpp is missing from MHF_MHFU_GENERATED: re-run games/mhfu/tools/prepare.py"
#endif
#include "mhfu_region_data.hpp" // generated from this release's regions/<disc>/symbols.toml [data]
#if defined(MHF_MHFU_MODULE)
#include "module_programs.hpp"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>

#if defined(MHF_HAS_FRONTEND)
#include "guide.hpp"
#include "horn_songs.hpp"
#include "logic_rate.hpp"
#include "look_bot.hpp"
#include "action_state.hpp"
#include "../../shared/hunter_state.hpp"
#include "achievement_notices.hpp"
#include "light_logic.hpp"
#include "loadouts.hpp"
#include "rumble_logic.hpp"
#include "weapon_tree.hpp"
#include "wide_backdrops.hpp"
#include "wide_place.hpp"
#include "psp_frontend.hpp"
#include "damage/hud.hpp"
#include "shadow_textures.hpp"
#endif
#include <cstdlib>
#include <cstring>
#include <exception>
#include <chrono>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

// The PSP's system languages, by the value sceUtilityGetSystemParamInt(8) reports for each.
constexpr std::pair<std::string_view, int> kLanguages[] = {
    {"jp", 0}, {"en", 1}, {"fr", 2}, {"es", 3}, {"de", 4}, {"it", 5},
};

// Where the boot's language screen waits: the region map's data entry (`mh_language_screen_stage` in its
// symbols.toml), generated into mhfu_region_data.hpp. Never a number here — the same address means something else in
// another build, so pressing at it there could answer the wrong screen. A release whose map does not name it (the
// Japanese one, single-language and with no such screen) only gets the language preselected, with no press at all.
constexpr auto kLanguageScreenStageAddress =
    mhf::psp::generated::mhfu_region_data::mh_language_screen_stage;
constexpr std::uint32_t kLanguageScreenStageValue = 7u;

namespace mhf::psp::generated {
std::span<const Program *const> mhfu_programs();
}

namespace {

using mhf::psp::Context;
using mhf::psp::Runtime;
namespace region = mhf::psp::generated::mhfu_region_data;
namespace fight = mhf::mhfu::fight;
using mhf::mhfu::FightDriver;

// What the host keeps for one game belongs to its runtime (Runtime::state), so several games can run side by side in
// one process (split screen), each with its own switches and state: each part below has its own struct. The switches
// the in-game menu turns while playing are atomics (the frontend sets them from its own thread).
mhf::mhfu::Gathering &gathering(Runtime &rt) { return rt.state<mhf::mhfu::Gathering>(); }
void on_gathering_update(Runtime &rt, Context &ctx) { gathering(rt).update(rt, ctx); }
void keep_data_install_option(Runtime &rt);
void on_pad_updated(Runtime &rt, Context &ctx) {
    keep_data_install_option(rt);
    gathering(rt).pad_updated(rt, ctx);
}

struct Switches {
    std::string log_tag = "[mhfu]";            // split screen: "[mhfu p2]", the player whose game logs
    bool log_overlays = true;                  // --quiet-overlays turns it off
    std::atomic<bool> fast_supply_box{false};  // --fast-supply-box
    bool data_install_from_disc = false;       // --data-install-from-disc
    bool hide_download = false;                // --hide-download
    std::atomic<bool> sharpness_gauge{false};  // --sharpness-gauge
    std::atomic<bool> monster_health{false};   // --monster-health
    std::atomic<bool> monster_health_numbers{false}; // --monster-health-numbers
    std::atomic<int> rumble{0};                // --rumble
    std::atomic<int> light_bar{0};             // --light-bar
    std::atomic<int> village_draw_distance{100};     // --village-draw-distance, in percent of the PSP's
};

// The "0" the element value formats print after the value, for every language a release can load; each release maps
// its own languages. The chosen language's menu text is loaded at run time, each language at its own place, so only
// that language's entries hold the formats.
constexpr std::array kElementValueFormatZeros{
    region::mh_element_value_format_zero_en, region::mh_dual_element_value_zero_en,
    region::mh_element_value_format_zero_fr, region::mh_dual_element_value_zero_fr,
    region::mh_element_value_format_zero_de, region::mh_dual_element_value_zero_de,
    region::mh_element_value_format_zero_es, region::mh_dual_element_value_zero_es,
    region::mh_element_value_format_zero_it, region::mh_dual_element_value_zero_it,
    region::mh_element_value_format_zero_ja, region::mh_dual_element_value_zero_ja,
};

// --true-weapon-values needs the multipliers and the formats of at least one language; a release without them does not
// offer it.
// The FUComplete program (MHF_MHFU_PROGRAM_NAME mhfu-fuc): its own options replace true weapon values, and it rewrites
// the camera function the analog camera's call patches are in (they do not run there).
#if defined(MHF_MHFU_FUC) && MHF_MHFU_FUC
constexpr bool kFucomplete = true;
#else
constexpr bool kFucomplete = false;
#endif

constexpr bool kTrueWeaponValuesMapped =
    region::mh_attack_display_multipliers &&
    std::ranges::any_of(kElementValueFormatZeros, [](const auto &zero) { return zero.has_value(); });

// True when the byte at `zero` is the "0" that ends a "%<digit>d0" format: the loaded language's text is there, not
// another language's (and not one this function already cut short). The "0" must be the format's last character, so
// cutting it never drops more text.
bool is_value_format_zero(const psprecomp::GuestMemory &memory, std::uint32_t zero) {
    const std::uint8_t width = memory.load8(zero - 2u);
    return memory.load8(zero - 3u) == '%' && width >= '0' && width <= '9' && memory.load8(zero - 1u) == 'd' &&
           memory.load8(zero) == '0' && memory.load8(zero + 1u) == 0;
}

// Menus show a weapon's attack multiplied by its class's display multiplier / 100, and print a "0" after element
// values; damage uses the stored values. Writing 100 into every multiplier and ending the format text before that "0"
// shows the stored values. Done on every host poll: the game loads the format text after start-up and again when the
// player changes the language.
// The in-game menu turns it on and off while playing: off puts the game's multipliers back (read when the executable
// is loaded) and the "0" this cut, when the format text it cut is still there.
constexpr std::uint32_t kWeaponClasses = 11;
struct TrueWeaponValues {
    std::atomic<bool> on{false};
    std::array<std::uint32_t, kWeaponClasses> display_multipliers{}; // the game's own, from the executable
    bool shown = false;                                               // the multipliers hold 100 now
};

void read_display_multipliers([[maybe_unused]] Runtime &rt) {
    if constexpr (kTrueWeaponValuesMapped) {
        TrueWeaponValues &values = rt.state<TrueWeaponValues>();
        for (std::uint32_t i = 0; i < kWeaponClasses; ++i) {
            values.display_multipliers[i] = rt.memory().load32(*region::mh_attack_display_multipliers + i * 4u);
        }
    }
}

// True when the format at `zero` is one this cut short: "%<digit>d" then the end of the text where the "0" was.
bool is_cut_value_format(const psprecomp::GuestMemory &memory, std::uint32_t zero) {
    const std::uint8_t width = memory.load8(zero - 2u);
    return memory.load8(zero - 3u) == '%' && width >= '0' && width <= '9' && memory.load8(zero - 1u) == 'd' &&
           memory.load8(zero) == 0 && memory.load8(zero + 1u) == 0;
}

void show_true_weapon_values([[maybe_unused]] Runtime &rt) {
    if constexpr (kTrueWeaponValuesMapped) {
        TrueWeaponValues &values = rt.state<TrueWeaponValues>();
        const bool on = values.on.load();
        if (!on && !values.shown) return;
        for (std::uint32_t i = 0; i < kWeaponClasses; ++i) {
            rt.memory().store32(*region::mh_attack_display_multipliers + i * 4u, on ? 100u : values.display_multipliers[i]);
        }
        for (const auto &zero : kElementValueFormatZeros) {
            if (!zero) continue;
            if (on && is_value_format_zero(rt.memory(), *zero)) rt.memory().store8(*zero, std::uint8_t{0});
            if (!on && is_cut_value_format(rt.memory(), *zero)) rt.memory().store8(*zero, std::uint8_t{'0'});
        }
        values.shown = on;
    }
}

// Scripted input for unattended runs: "12.5:cross,15:start" presses each button for 150 ms at that time;
// "20:sup/3" holds the analog stick up (sup, sdown, sleft, sright), the right one (rup, rdown, rleft, rright) or a button for 3 seconds.
struct ScriptedPress {
    double at_seconds;
    std::uint32_t buttons;
    double duration = 0.15;
    int stick_x = 0, stick_y = 0;
    float right_x = 0.0f, right_y = 0.0f;
};

std::vector<ScriptedPress> parse_input_script(const std::string &text) {
    static const std::pair<const char *, std::uint32_t> names[] = {
        {"cross", mhf::psp::buttons::kCross}, {"circle", mhf::psp::buttons::kCircle},
        {"square", mhf::psp::buttons::kSquare}, {"triangle", mhf::psp::buttons::kTriangle},
        {"start", mhf::psp::buttons::kStart}, {"select", mhf::psp::buttons::kSelect},
        {"up", mhf::psp::buttons::kUp}, {"down", mhf::psp::buttons::kDown},
        {"left", mhf::psp::buttons::kLeft}, {"right", mhf::psp::buttons::kRight},
        {"l", mhf::psp::buttons::kLTrigger}, {"r", mhf::psp::buttons::kRTrigger},
    };
    std::vector<ScriptedPress> out;
    std::size_t start = 0;
    while (start < text.size()) {
        const auto comma = text.find(',', start);
        const std::string item = text.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        const auto colon = item.find(':');
        if (colon != std::string::npos) {
            std::string name = item.substr(colon + 1);
            double duration = 0.15;
            if (const auto slash = name.find('/'); slash != std::string::npos) {
                duration = std::stod(name.substr(slash + 1));
                name.resize(slash);
            }
            const double at = std::stod(item.substr(0, colon));
            for (const auto &[n, bit] : names) {
                if (name == n) out.push_back({at, bit, duration});
            }
            if (name == "sup") out.push_back({at, 0, duration, 0, -127});
            if (name == "sdown") out.push_back({at, 0, duration, 0, 127});
            if (name == "sleft") out.push_back({at, 0, duration, -127, 0});
            if (name == "sright") out.push_back({at, 0, duration, 127, 0});
            // The right stick, which the frontend also makes the d-pad (map_input).
            if (name == "rup") out.push_back({at, mhf::psp::buttons::kUp, duration, 0, 0, 0.0f, -1.0f});
            if (name == "rdown") out.push_back({at, mhf::psp::buttons::kDown, duration, 0, 0, 0.0f, 1.0f});
            if (name == "rleft") out.push_back({at, mhf::psp::buttons::kLeft, duration, 0, 0, -1.0f, 0.0f});
            if (name == "rright") out.push_back({at, mhf::psp::buttons::kRight, duration, 0, 0, 1.0f, 0.0f});
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}

// --skip-intro. The demo_task overlay runs the start-up screens one after another (the memory stick check, the violence
// notice, the company and audio logos, the opening movie, the title screen): each, when it ends, names the next screen
// by a record {0, -1, screen, 0} in the overlay's data. The region map names two of those words: the screen that follows
// the memory stick check, and the title screen as the game's own shortcut to it names it. Copying the second into the
// first sends the boot from the memory stick check straight to the title screen. The title's own wait still plays the
// logos and the movie when left alone, as the original does.
constexpr bool kSkipIntroMapped = region::mh_intro_first_scene.has_value() && region::mh_intro_title_scene.has_value();
struct Intro {
    bool skip = false;        // --skip-intro
    bool sounds_done = false; // the title screen has its sounds (on_intro_title_screen)
};

// A next-screen record of `overlay` around the screen word at `address`.
bool scene_record_at(psprecomp::GuestMemory &memory, const mhf::psp::Program &overlay, std::uint32_t address) {
    const std::uint32_t screen = memory.load32(address);
    return memory.load32(address - 8) == 0u && memory.load32(address - 4) == 0xFFFFFFFFu && memory.load32(address + 4) == 0u &&
           screen >= overlay.code_start && screen < overlay.code_end;
}

// The skipped screens are also where the game loads its sounds: the violence notice (Europe and North America) or the
// company logo (Japan) loads the sound effects, one set a frame, and the company logo the sound banks, one a frame, each
// by a step function of demo_sub.ovl that the screen calls every frame until it reports done. Without them the title
// screen and the menus are silent. So while the title screen runs, the host takes the same steps for it, in the same
// order; it is done within about a second. Once per start: later visits to the title (after quitting a game) come by
// the game's own shortcut, with the sounds already in.
constexpr bool kIntroSoundsMapped = kSkipIntroMapped && region::mh_intro_sound_sets.has_value() &&
                                    region::mh_intro_sound_banks.has_value() && region::mh_intro_sub.has_value();

void on_intro_title_screen([[maybe_unused]] Runtime &rt, [[maybe_unused]] Context &ctx) {
    if constexpr (kIntroSoundsMapped) {
        Intro &intro = rt.state<Intro>();
        if (!intro.skip || intro.sounds_done) return;
        const mhf::psp::Program *sub = rt.active_overlay_at(*region::mh_intro_sound_banks);
        if (sub == nullptr || !std::string_view(sub->name).ends_with("_ovl_demo_sub")) return;
        const std::uint32_t object = rt.memory().load32(*region::mh_intro_sub);
        if (object == 0 || !rt.memory().contains(object)) return;
        constexpr std::uint8_t kSetsLoaded = 0x02, kBanksLoaded = 0x04; // the flags the two steps set when done
        const std::uint8_t flags = rt.memory().load8(object);
        if ((flags & kBanksLoaded) != 0) {
            intro.sounds_done = true;
            return;
        }
        Context call = ctx;
        call.gpr[4] = object;
        rt.call(call, (flags & kSetsLoaded) != 0 ? *region::mh_intro_sound_banks : *region::mh_intro_sound_sets);
    }
}

// When demo_task has just been loaded: points the screen after the memory stick check at the title screen. Nothing is
// written unless both words hold such records of that overlay, so a release whose data differs keeps its intro.
void skip_intro(Runtime &rt) {
    if constexpr (kSkipIntroMapped) {
        const std::uint32_t first = *region::mh_intro_first_scene, title = *region::mh_intro_title_scene;
        const mhf::psp::Program *overlay = rt.active_overlay_at(first);
        if (overlay == nullptr || !std::string_view(overlay->name).ends_with("_ovl_demo_task")) return;
        psprecomp::GuestMemory &memory = rt.memory();
        if (!scene_record_at(memory, *overlay, first) || !scene_record_at(memory, *overlay, title)) {
            std::fprintf(stderr, "%s --skip-intro: the start-up screens are not where the region map says, ignored\n",
                         rt.state<Switches>().log_tag.c_str());
            return;
        }
        memory.store32(first, memory.load32(title));
    }
}

void autotest_overlay(Runtime &rt, std::uint32_t image); // the test autopilot's list of overlays loaded, below

// Hook on mh_overlay_prepare(image, size): the overlay image (header included) is already in guest memory and its
// static initializers are about to run, so its recompiled code must become the active one for its region now.
void on_overlay_prepare(Runtime &rt, Context &ctx) {
    const std::uint32_t image = ctx.gpr[4];
    const auto overlay_id = static_cast<std::int32_t>(rt.memory().load32(image + 4));
#if defined(MHF_HAS_FRONTEND)
    rt.state<mhf::mhfu::damage::Hud>().clear();
#endif
    const bool ok = rt.activate_overlay(overlay_id, &ctx);
    if (rt.state<Switches>().log_overlays || !ok) {
        std::fprintf(stderr, "%s overlay %d %s at %08X\n", rt.state<Switches>().log_tag.c_str(), overlay_id,
                     ok ? "activated" : "UNKNOWN", image);
    }
    if (ok && rt.state<Intro>().skip) skip_intro(rt);
    if (ok) mhf::mhfu::logic_rate::overlay_changed(rt);
    if (ok) autotest_overlay(rt, image);
}

// --fast-supply-box. Taking an item out of the supply box sets a cooldown in the Player to 30 frames, and the box ignores
// every button until mh_supply_box_update has counted it down to 0. The offset is the same in the three releases.
constexpr std::uint32_t kPlayerSupplyBoxCooldown = 0x55E; // u8, frames
constexpr std::uint8_t kFastSupplyBoxFrames = 2;          // what is left of it: the box takes the next button 2 frames later

// --hall-change-equipment. The hall's Small Item Box refuses Change Equipment (mh_hall_box_change_equipment_gate), and
// the swap the home chest runs loads the new pieces into model slot 1, then trades them with the player's (slot 0). In
// an online hall slot 1 is another hunter, whose model the swap would overwrite (the game crashed). The region map's
// patches make the swap use slot 4, which the lobby gives no memory: on_lobby_model_memory_set gives it a block of its
// own, the size of slot 0's, each time lobby_task has set the model memory up (village and hall alike).
constexpr const char *kHallEquipmentPatches[] = {
    "mh_hall_box_change_equipment_gate", "mh_equip_swap_unload_slot_a",    "mh_equip_swap_unload_slot_b",
    "mh_equip_swap_model_slot",          "mh_equip_swap_release_weapon_a", "mh_equip_swap_release_weapon_b",
    "mh_equip_swap_weapon_slot",         "mh_equip_swap_copy_source",      "mh_equip_swap_release_slot",
};
constexpr bool kHallEquipmentMapped = region::mh_obj_manager.has_value();
// ObjManager's model memory tables, 6 slots of 8 pieces (index slot * 8 + piece).
constexpr std::uint32_t kObjMapEntries = 0x800A8;         // {u8 load; u32 size}[48], load 1 = fixed memory
constexpr std::uint32_t kObjResourceAddresses = 0x80258;  // u32[48]
constexpr std::uint32_t kObjResourceSizes = 0x80318;      // u32[48]
constexpr std::uint32_t kObjResourceStates = 0x803D8;     // u8[48], 3 = loaded
constexpr std::uint32_t kObjResourceFiles = 0x80408;      // u16[48], FFFF = none
constexpr std::uint32_t kModelPieces = 8;
constexpr std::uint32_t kStagingSlot = 4;                 // the patches' slot: free in the village and the hall
constexpr std::uint32_t kStagingBlockSize = 0x30000;      // slot 0 takes 0x29000 in the hall
// Each player slot also has 0x1A800 bytes of VRAM (ObjManager::getPlayerFixVram: base + slot * 0x1A800), which the lobby
// sets up for slots 0-3 only: the staging slot's would be the hall's other models, whose display lists then break. It
// gets its part in main memory instead, which the GE draws from as well.
constexpr std::uint32_t kPlayerFixVramSize = 0x1A800;
// What one game keeps for it (Runtime::state).
struct HallEquipment {
    std::uint32_t staging_block = 0, staging_fix_vram = 0;
    std::vector<std::array<std::uint8_t, 6>> appearance_reloads; // hunters whose entry changed, for the lobby
};

// The hall's box menu takes its texts from its own list, whose Change Equipment text is drawn greyed; it gets the
// village's, white like the other entries.
void show_hall_change_equipment(psprecomp::GuestMemory &m) {
    if constexpr (region::mh_box_menu_texts_village.has_value() && region::mh_box_menu_texts_hall.has_value()) {
        constexpr std::uint32_t kChangeEquipmentEntry = 3 * 2;
        const std::uint32_t village = *region::mh_box_menu_texts_village + kChangeEquipmentEntry;
        const std::uint32_t hall = *region::mh_box_menu_texts_hall + kChangeEquipmentEntry;
        if (!m.contains(village, 2) || !m.contains(hall, 2)) return;
        const std::uint16_t text = m.load16(village);
        if (m.load16(hall) != text) m.store16(hall, text);
    }
}

void on_lobby_model_memory_set(Runtime &rt, Context &) {
    if constexpr (kHallEquipmentMapped) {
        psprecomp::GuestMemory &m = rt.memory();
        show_hall_change_equipment(m);
        const std::uint32_t objects = m.load32(*region::mh_obj_manager);
        if (objects == 0 || !m.contains(objects + kObjResourceFiles, 2 * 6 * kModelPieces)) return;
        std::uint32_t total = 0;
        for (std::uint32_t piece = 0; piece < kModelPieces; ++piece) {
            if (m.load8(objects + kObjMapEntries + piece * 8) != 1) return; // slot 0 not in fixed memory: not set up yet
            total += (m.load32(objects + kObjMapEntries + piece * 8 + 4) + 63u) & ~63u;
        }
        if (total > kStagingBlockSize) {
            std::fprintf(stderr, "[hall-equipment] slot 0 needs 0x%X bytes, more than the staging block\n", total);
            return;
        }
        const std::uint32_t staging_block = rt.state<HallEquipment>().staging_block;
        if (staging_block == 0) return; // reserved at start (reserve_staging_block)
        std::uint32_t at = staging_block;
        for (std::uint32_t piece = 0; piece < kModelPieces; ++piece) {
            const std::uint32_t size = m.load32(objects + kObjMapEntries + piece * 8 + 4);
            const std::uint32_t entry = kStagingSlot * kModelPieces + piece;
            m.store8(objects + kObjMapEntries + entry * 8, 1);
            m.store32(objects + kObjMapEntries + entry * 8 + 4, size);
            m.store32(objects + kObjResourceAddresses + entry * 4, at);
            m.store32(objects + kObjResourceSizes + entry * 4, size);
            m.store8(objects + kObjResourceStates + entry, 0);
            m.store16(objects + kObjResourceFiles + entry * 2, 0xFFFF);
            at += (size + 63u) & ~63u;
        }
    }
}

// Before getPlayerFixVram returns v1 + v0 (in the jr's delay slot): a1 is slot * 0x1A800, v1 the lobby's VRAM base + a1.
void on_player_fix_vram_end(Runtime &rt, Context &ctx) {
    const std::uint32_t staging = rt.state<HallEquipment>().staging_fix_vram;
    if (staging != 0 && ctx.gpr[5] == kStagingSlot * kPlayerFixVramSize) ctx.gpr[3] = staging;
}

// The staging slot's memory comes from the user partition, before the game starts and takes what is free: the game's
// file loader leaves a buffer below 0x08800000 empty (the swap then found no weapon and crashed).
void reserve_staging_block(Runtime &rt) {
    HallEquipment &hall = rt.state<HallEquipment>();
    const std::uint32_t free_before = rt.user_free();
    if (const auto block = rt.allocate_user_block("hall equipment staging slot", kStagingBlockSize)) hall.staging_block = *block;
    std::fprintf(stderr, "[hall-equipment] staging slot memory at 0x%08X (user partition had 0x%X free)\n", hall.staging_block,
                 free_before);
    if (const auto block = rt.allocate_user_block("hall equipment staging slot VRAM part", kPlayerFixVramSize)) hall.staging_fix_vram = *block;
}

// The others see a hunter's equipment only from the block the game sends when the hunter enters the hall. After a swap
// the game program sends its own message (Runtime::send_adhoc_message): the 6 equipment entries. Each receiving
// program writes them into that hunter's peer entry and, in the lobby, has the game queue the hunter's departure and
// arrival, which load the model again from the entry, as when someone leaves and comes back.
constexpr std::uint32_t kGameSysEquipment = 0x4C0;   // 6 entries of 12 bytes {u8 kind, u8 piece, u16 id, ...}
constexpr std::uint32_t kEquipmentEntries = 6, kEquipmentEntrySize = 12;
constexpr std::uint32_t kPeerCount = 0xEE3, kPeerEntries = 0x57C, kPeerEntrySize = 0xC8, kPeerEquipment = 0x40;
constexpr std::uint32_t kLobbySlotMacs = 0x50;       // lobby object: the MAC of each player slot, 8 bytes apart
constexpr std::uint8_t kMessageEquipment = 'E', kMessageVersion = 1;
constexpr std::size_t kEquipmentMessageSize = 8 + kEquipmentEntries * kEquipmentEntrySize;
// The hunter's name, for the ad hoc server when the player gave no nickname ("" when none is loaded or it is not mapped).
std::string hunter_name(Runtime &rt) { return mhf::shared::hunter_name(rt, region::mh_game_sys_ptr.value_or(0), 0x4A0); }

constexpr bool kHallAppearanceMapped = region::mh_game_sys_ptr && region::mh_peer_table_ptr &&
                                       region::mh_lobby_player_queue_ptr && region::mh_lobby_player_leave &&
                                       region::mh_lobby_player_arrive && region::mh_hall_local_mac;

std::string mac_text(const std::array<std::uint8_t, 6> &mac) {
    char text[18];
    std::snprintf(text, sizeof text, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return text;
}

// The peer entry of `mac`, or 0.
std::uint32_t find_peer(psprecomp::GuestMemory &m, const std::array<std::uint8_t, 6> &mac) {
    const std::uint32_t table = m.load32(*region::mh_peer_table_ptr);
    if (table == 0 || !m.contains(table, kPeerEntries + 4 * kPeerEntrySize)) return 0;
    const auto count = static_cast<std::int8_t>(m.load8(table + kPeerCount));
    for (int i = 0; i < count && i < 4; ++i) {
        const std::uint32_t entry = table + kPeerEntries + static_cast<std::uint32_t>(i) * kPeerEntrySize;
        bool same = true;
        for (std::uint32_t b = 0; b < 6 && same; ++b) same = m.load8(entry + b) == mac[b];
        if (same) return entry;
    }
    return 0;
}

// Writes 6 equipment entries into a hunter's row of the peer table, matched by piece (byte 1), whatever the order.
bool store_row_equipment(psprecomp::GuestMemory &m, std::uint32_t row, std::span<const std::uint8_t> equipment) {
    bool changed = false;
    for (std::uint32_t i = 0; i < kEquipmentEntries; ++i) {
        const auto in = equipment.subspan(i * kEquipmentEntrySize, kEquipmentEntrySize);
        for (std::uint32_t j = 0; j < kEquipmentEntries; ++j) {
            const std::uint32_t slot = row + kPeerEquipment + j * kEquipmentEntrySize;
            if (m.load8(slot + 1) != in[1]) continue;
            for (std::uint32_t b = 0; b < kEquipmentEntrySize; ++b) {
                if (m.load8(slot + b) != in[b]) { m.store8(slot + b, in[b]); changed = true; }
            }
            break;
        }
    }
    return changed;
}

void send_equipment_message(Runtime &rt) {
    if constexpr (kHallAppearanceMapped) {
        psprecomp::GuestMemory &m = rt.memory();
        const std::uint32_t game = m.load32(*region::mh_game_sys_ptr);
        if (game == 0 || !m.contains(game + kGameSysEquipment, kEquipmentEntries * kEquipmentEntrySize)) return;
        std::vector<std::uint8_t> message(kEquipmentMessageSize, 0);
        std::copy(Runtime::kAdhocMessageMagic.begin(), Runtime::kAdhocMessageMagic.end(), message.begin());
        message[4] = kMessageEquipment;
        message[5] = kMessageVersion;
        for (std::uint32_t i = 0; i < kEquipmentEntries * kEquipmentEntrySize; ++i) message[8 + i] = m.load8(game + kGameSysEquipment + i);
        // A quest takes every hunter's equipment, this one's included, from the peer table, while this hunter's model
        // stays the one the swap loaded. Left as it was on entering the hall, the row gave the new weapon the old one's
        // class: a class with a second model (shield, second blade, quiver) then crashed the quest's first frame.
        std::array<std::uint8_t, 6> self{};
        m.copy_out(*region::mh_hall_local_mac, self);
        if (const std::uint32_t row = find_peer(m, self); row != 0) store_row_equipment(m, row, std::span<const std::uint8_t>(message).subspan(8));
        rt.send_adhoc_message(std::move(message));
        std::fprintf(stderr, "[hall-equipment] equipment sent to the hall (weapon %04X)\n", m.load16(game + kGameSysEquipment + 2));
    }
}

void on_adhoc_message(Runtime &rt, const std::array<std::uint8_t, 6> &source, std::span<const std::uint8_t> message) {
    if constexpr (kHallAppearanceMapped) {
        if (message.size() < kEquipmentMessageSize || message[4] != kMessageEquipment || message[5] != kMessageVersion) return;
        psprecomp::GuestMemory &m = rt.memory();
        const std::uint32_t entry = find_peer(m, source);
        if (entry == 0) {
            std::fprintf(stderr, "[hall-equipment] equipment from %s, not in the hall's peers\n", mac_text(source).c_str());
            return;
        }
        const bool changed = store_row_equipment(m, entry, message.subspan(8));
        std::fprintf(stderr, "[hall-equipment] equipment from %s%s\n", mac_text(source).c_str(), changed ? ", reloading its model" : ", unchanged");
        auto &reloads = rt.state<HallEquipment>().appearance_reloads;
        if (changed && std::find(reloads.begin(), reloads.end(), source) == reloads.end()) {
            reloads.push_back(source);
        }
    }
}

// Each frame in the hall (a0 the lobby object): a hunter whose equipment changed leaves its slot and arrives again.
void on_lobby_peers_update(Runtime &rt, Context &ctx) {
    if constexpr (kHallAppearanceMapped) {
        auto &reloads = rt.state<HallEquipment>().appearance_reloads;
        if (reloads.empty()) return;
        psprecomp::GuestMemory &m = rt.memory();
        const std::uint32_t lobby = ctx.gpr[4];
        const std::uint32_t queue = m.load32(*region::mh_lobby_player_queue_ptr);
        if (queue == 0 || !m.contains(lobby + kLobbySlotMacs, 4 * 8)) return;
        for (auto it = reloads.begin(); it != reloads.end();) {
            const std::uint32_t entry = find_peer(m, *it);
            int slot = 0;
            for (int k = 1; k < 4 && slot == 0 && entry != 0; ++k) {
                bool same = true;
                for (std::uint32_t b = 0; b < 6 && same; ++b) same = m.load8(lobby + kLobbySlotMacs + k * 8 + b) == (*it)[b];
                if (same) slot = k;
            }
            if (slot == 0) {
                std::fprintf(stderr, "[hall-equipment] %s has no player slot, no reload\n", mac_text(*it).c_str());
                it = reloads.erase(it);
                continue;
            }
            Context call = ctx;
            call.gpr[4] = queue;
            call.gpr[5] = static_cast<std::uint32_t>(slot);
            rt.call(call, *region::mh_lobby_player_leave);
            call = ctx;
            call.gpr[4] = queue;
            call.gpr[5] = static_cast<std::uint32_t>(slot);
            call.gpr[6] = entry + 0x20;
            rt.call(call, *region::mh_lobby_player_arrive);
            std::fprintf(stderr, "[hall-equipment] %s: slot %d leaves and arrives again\n", mac_text(*it).c_str(), slot);
            it = reloads.erase(it);
        }
    }
}

// The copy's mode (a3) is set in the call's delay slot from its source slot (a2), which mh_equip_swap_copy_source made
// 4: mode 1 is the home swap's, which trades only the pieces both slots hold.
void on_model_slots_copy(Runtime &rt, Context &ctx) {
    if (ctx.gpr[6] != kStagingSlot || ctx.gpr[7] != kStagingSlot) return;
    ctx.gpr[7] = 1;
    send_equipment_message(rt);
    if (std::getenv("MHF_HALL_EQUIPMENT_DEBUG") == nullptr) return;
    psprecomp::GuestMemory &m = rt.memory();
    const std::uint32_t objects = ctx.gpr[4];
    for (std::uint32_t piece = 0; piece < kModelPieces; ++piece) {
        const std::uint32_t entry = kStagingSlot * kModelPieces + piece;
        const std::uint32_t address = m.load32(objects + kObjResourceAddresses + entry * 4);
        std::fprintf(stderr, "[hall-equipment] copy: slot 4 piece %u file %04X state %u at 0x%08X first word %08X\n", piece,
                     m.load16(objects + kObjResourceFiles + entry * 2), m.load8(objects + kObjResourceStates + entry), address,
                     m.contains(address, 4) ? m.load32(address) : 0u);
    }
}

// --hall-felyne-meal. Seated at a hall table (the seat's idle step), Triangle, which the seat leaves unused, opens the
// Felyne Kitchen's own meal menu: the same meals for the chefs hired, the same price, paid in the menu. Ordering runs
// what the kitchen runs around its eating scene (the rolls, which meal the two ingredients make, the effects and skills
// with their messages in the log, the eaten flag), without the scene, its music or its camera. game_sub.ovl, which holds the
// kitchen, is loaded in the hall.
constexpr bool kHallMealMapped = region::mh_kitchen_ptr && region::mh_meal_menu_open && region::mh_meal_menu_update &&
                                 region::mh_meal_mode_set && region::mh_meal_clear && region::mh_meal_ordered &&
                                 region::mh_meal_roll && region::mh_meal_roll_skills && region::mh_meal_start_skills &&
                                 region::mh_meal_combine && region::mh_meal_apply && region::mh_meal_clear_skills &&
                                 region::mh_meal_set_eaten && region::mh_meal_eaten && region::mh_kitchen_chef_count;
constexpr std::uint32_t kPadTriangle = 0x1000;
struct HallMeal {
    std::uint32_t player = 0;  // the seated local hunter while the menu is open, else 0
    bool closed = false;       // the menu closed this frame: its last press is not the seat's
    bool guide = false;        // this frame's guide is the seat's Stand Up
};

std::uint32_t meal_call(Runtime &rt, const Context &ctx, std::uint32_t function, std::uint32_t a0 = 0, std::uint32_t a1 = 0) {
    Context call = ctx;
    call.gpr[4] = a0;
    call.gpr[5] = a1;
    rt.call(call, function);
    return call.gpr[2];
}

// The action guide: seated, it shows "Square: Stand Up"; a second line below it, drawn the way the guide draws its
// second lines (the hall's door), shows "Triangle: Order Food" while the hunter can still eat.
constexpr bool kHallMealGuideMapped = region::mh_text_manager_ptr && region::mh_text_get && region::mh_guide_colon_text &&
                                      region::mh_guide_order_food_text && region::mh_font_ptr && region::mh_font_print_at && region::mh_font_text_width &&
                                      region::mh_guide_format && region::mh_guide_box && region::mh_guide_button;
constexpr std::uint32_t kGuideTriangleSprite = 0x34; // the hall door's Select Destination (Square 0x35, Circle 0x32)
constexpr std::uint32_t kGuideFrameColour = 0x801D3905;
constexpr std::uint32_t kGuideCockpitAlpha = 0x535;  // s8 in the cockpit

void on_hall_guide_stand_up(Runtime &rt, Context &ctx) {
    if constexpr (kHallMealMapped && kHallMealGuideMapped) {
        constexpr std::uint32_t kPlayerSeatStep = 0x1D5; // 2: seated, idle
        HallMeal &meal = rt.state<HallMeal>();
        meal.guide = meal.player == 0 && rt.memory().load8(ctx.gpr[19] + kPlayerSeatStep) == 2 &&
                            meal_call(rt, ctx, *region::mh_meal_eaten) == 0 &&
                            static_cast<std::int32_t>(meal_call(rt, ctx, *region::mh_kitchen_chef_count)) > 0;
    }
}

void on_hall_guide_done(Runtime &rt, Context &ctx) {
    if constexpr (kHallMealMapped && kHallMealGuideMapped) {
        HallMeal &meal = rt.state<HallMeal>();
        if (!meal.guide) return;
        meal.guide = false;
        psprecomp::GuestMemory &m = rt.memory();
        const std::uint32_t texts = m.load32(*region::mh_text_manager_ptr);
        const std::uint32_t font = m.load32(*region::mh_font_ptr);
        const std::uint32_t cockpit = ctx.gpr[20];
        if (texts == 0 || font == 0 || cockpit == 0) return;
        const std::uint32_t colon = meal_call(rt, ctx, *region::mh_text_get, texts, m.load16(*region::mh_guide_colon_text));
        const std::uint32_t order = meal_call(rt, ctx, *region::mh_text_get, texts, m.load16(*region::mh_guide_order_food_text));
        constexpr std::uint32_t kLineY = 0x20; // the first line's frame is at 0x10, 16 high
        Context call = ctx;
        call.gpr[4] = font;
        call.gpr[5] = 0x24;
        call.gpr[6] = kLineY + 2;
        call.gpr[7] = *region::mh_guide_format;
        call.gpr[8] = colon;
        call.gpr[9] = order;
        rt.call(call, *region::mh_font_print_at);
        call = ctx;
        call.gpr[4] = cockpit;
        call.gpr[5] = 0;
        call.gpr[6] = kLineY;
        const auto text_width = static_cast<std::int32_t>(meal_call(rt, ctx, *region::mh_font_text_width, font, order));
        const std::int32_t width = std::max(static_cast<std::int32_t>(static_cast<std::int16_t>(ctx.gpr[18])), (text_width + 4) * 7 + 0x24);
        call.gpr[7] = static_cast<std::uint32_t>(width);
        call.gpr[8] = 0x10;
        call.gpr[9] = kGuideFrameColour;
        call.gpr[10] = 0;
        rt.call(call, *region::mh_guide_box);
        call = ctx;
        call.gpr[4] = cockpit;
        call.gpr[5] = 0x10;
        call.gpr[6] = kLineY;
        call.gpr[7] = kGuideTriangleSprite;
        call.gpr[8] = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(m.load8(cockpit + kGuideCockpitAlpha))));
        call.gpr[9] = 0x14;
        rt.call(call, *region::mh_guide_button);
    }
}

// Each frame a hunter sits at a table, before the seat reads the buttons: the open menu runs here.
void on_hall_seat_update(Runtime &rt, Context &ctx) {
    if constexpr (kHallMealMapped) {
        HallMeal &meal = rt.state<HallMeal>();
        if (meal.player == 0) return;
        if (ctx.gpr[17] != meal.player) return; // another hunter's seat
        const std::uint32_t kitchen = rt.memory().load32(*region::mh_kitchen_ptr);
        if (kitchen == 0) {
            meal = {};
            return;
        }
        const auto result = static_cast<std::int32_t>(meal_call(rt, ctx, *region::mh_meal_menu_update, kitchen));
        if (result == 0) return;
        if (result == 1) { // paid: what the kitchen runs around its eating scene
            meal_call(rt, ctx, *region::mh_meal_roll, kitchen);
            meal_call(rt, ctx, *region::mh_meal_ordered, kitchen);
            meal_call(rt, ctx, *region::mh_meal_roll_skills, kitchen);
            meal_call(rt, ctx, *region::mh_meal_start_skills, kitchen);
            meal_call(rt, ctx, *region::mh_meal_combine, kitchen);
            meal_call(rt, ctx, *region::mh_meal_apply, kitchen);
            meal_call(rt, ctx, *region::mh_meal_clear_skills, kitchen);
            meal_call(rt, ctx, *region::mh_meal_set_eaten);
            std::fprintf(stderr, "[hall-meal] ordered\n");
        }
        meal = {};
        meal.closed = true;
    }
}

// The local hunter seated, a0 its pressed buttons: Triangle opens the menu; while it is open the seat sees none.
void on_hall_seat_buttons(Runtime &rt, Context &ctx) {
    if constexpr (kHallMealMapped) {
        HallMeal &meal = rt.state<HallMeal>();
        if (meal.player != 0 || meal.closed) {
            meal.closed = false;
            ctx.gpr[4] = 0;
            return;
        }
        if ((ctx.gpr[4] & kPadTriangle) == 0) return;
        const std::uint32_t kitchen = rt.memory().load32(*region::mh_kitchen_ptr);
        if (kitchen == 0) return;
        if (meal_call(rt, ctx, *region::mh_meal_eaten) != 0) {
            std::fprintf(stderr, "[hall-meal] already eaten since the last quest\n");
            return;
        }
        if (static_cast<std::int32_t>(meal_call(rt, ctx, *region::mh_kitchen_chef_count)) <= 0) {
            std::fprintf(stderr, "[hall-meal] no chef hired\n");
            return;
        }
        meal_call(rt, ctx, *region::mh_meal_mode_set, kitchen, 1);
        meal_call(rt, ctx, *region::mh_meal_clear, kitchen);
        meal_call(rt, ctx, *region::mh_meal_menu_open, kitchen);
        meal.player = ctx.gpr[17];
        ctx.gpr[4] = 0;
        std::fprintf(stderr, "[hall-meal] menu open\n");
    }
}
mhf::shared::SharpnessLayout sharpness_layout() {
    return {.game_sys = region::mh_game_sys.value_or(0),
            .player_manager = region::mh_player_manager.value_or(0),
            .cockpit = region::mh_cockpit.value_or(0),
            .weapons = region::mh_blademaster_weapons.value_or(0),
            .model_classes = region::mh_weapon_model_classes.value_or(0),
            .bars = region::mh_sharpness_bars.value_or(0),
            .cockpit_menu = 0x604, .most = 0x60C, .left = 0x10F2};
}

bool village_overlay_at(const Runtime &rt, std::uint32_t address);
bool quest_overlay_at(const Runtime &rt, std::uint32_t address);
bool training_overlay_at(const Runtime &rt, std::uint32_t address);

// The game's wait for its draw-done flag (region map mh_draw_wait): it reads the flag in a loop until an interrupt (a
// finished display list) sets it, which kept a core busy for as long as the drawing took and slowed busy scenes on
// machines with few cores, the projected shadows most. Hooked at its start: the host sleeps until an interrupt may be
// due, services it (the guest thread it wakes may set the flag) and looks again; the game's own loop then finds the
// flag set and returns.
void trace_hunter(Runtime &rt); // MHF_TRACE_HUNTER, below
// The test autopilot (autopilot_frame): the stick and Cross it holds for player 1 now (0: none).
// Each game has a thread of its own: what the autopilot keeps is that thread's, so that with MHF_AUTO_ALL=1 it drives every
// player's game and not only player 1's. (What has a destructor is made once and left: the PS5's libc frees such
// thread_local objects wrongly when the thread ends.)
thread_local int g_auto_lx = 0, g_auto_ly = 0;
thread_local bool g_auto_cross = false;
thread_local int g_auto_killed = 0; // large monsters the test autopilot saw die (MHF_END_AFTER_QUEST's result line)
thread_local std::uint32_t g_auto_buttons = 0; // more buttons the autopilot holds (autotest_frame's attacks)
thread_local int g_live_player = 0; // which player this thread's game is of, 1 the first
thread_local Runtime *g_auto_rt = nullptr; // the runtime the autopilot drives on this thread (player 1's, or everyone's)
thread_local double g_goto_done_at = -1; // second the last waypoint was reached; script times >= 1000 count from it
thread_local int g_teleports_done = 0;    // MHF_TELEPORT's places taken so far (from the first again for each quest of a chain)
thread_local double g_abandon_at = -1;    // a chain of quests (MHF_QUEST=a,b,...): the second the abandoning presses began
thread_local std::vector<ScriptedPress> &g_abandon_presses = *new std::vector<ScriptedPress>; // and those presses, their times from then (MHF_ABANDON)
std::uint32_t g_fight_camera = 0; // player 1's camera, as its update last copied the pad (the fight bot reads its yaw)
constexpr bool kDrawWaitMapped = region::mh_draw_done.has_value();
void on_draw_wait(Runtime &rt, Context &) {
    trace_hunter(rt);
    mhf::mhfu::logic_rate::frame_done(rt);
    if constexpr (kDrawWaitMapped) {
        const mhf::psp::gpu::LateFlips::Scope timed(mhf::psp::gpu::LateFlips::kDrawWait);
        while (rt.memory().load8(*region::mh_draw_done) == 0) {
            mhf::psp::abi::wait_for_interrupt(rt);
            mhf::psp::abi::service_interrupts(rt);
        }
    }
}

// --village-draw-distance (found 2026-12-14, the village elder popping in): the village's and the hall's people fade in
// and out with their distance from the camera (an alpha at +0x230; at 0 they are not drawn), nearer than 2000 or 3000
// (a bit at +0x4E9 picks which), and start shown or hidden by their distance from the hunter when they are made. Call
// patches at both comparisons (f20 holds the limit) move the limit: 300% shows them three times as far.
void on_village_draw_distance(Runtime &rt, Context &ctx) {
    const int percent = rt.state<Switches>().village_draw_distance.load();
    const float limit = ctx.fpr[20];
    if (percent != 100 && (limit == 2000.0f || limit == 3000.0f)) ctx.fpr[20] = limit * static_cast<float>(percent) / 100.0f;
}

// Hook on mh_supply_box_update(?, Player*), before the game counts the cooldown down.
// --fast-transitions. Going from one place to another (village, house, farm, kitchen, offline hall, Training School), or
// between a solo quest's zones, takes the game tens of frames on a black or "Now Loading" screen, one step of the loading a frame, at 30 frames a second; the files themselves
// are read at once. While such a screen hides everything, the frames follow each other without waiting: their number, so
// everything the game counts in frames, stays the same. The sound threads keep their own clock.
// The game's vblank handler starts a frame on every second vblank, and only when the main thread asked for one (the
// frame flag is 0). When every thread waits and it has, the handler is run at once as that second vblank.
// Each game's own (Runtime::state); the fade, the screen covered now, and the frames hurried on it.
struct Transitions {
    std::atomic<bool> on{false}; // the in-game menu turns it on and off while playing
    std::uint32_t fade_state = 0;
    std::uint16_t fade_step = 0;
    std::optional<std::chrono::steady_clock::time_point> since;
    const char *where = "";
    bool with_others = false;
    unsigned hurried_frames = 0;
    unsigned frames = 0;
    std::uint64_t last_frame = 0;
    std::array<std::uint32_t, 8> traced{};
};
constexpr bool kFastTransitionsMapped = region::mh_frame_started && region::mh_frame_vblanks && region::mh_fade_task &&
                                        region::mh_file_system &&
                                        region::mh_loading_screen_on && region::mh_task_overlay_code;
constexpr std::uint32_t kFadeState = 0x1C;         // FadeTask: u32, 3 = the screen is held covered
constexpr std::uint32_t kFadeHeld = 3;
constexpr std::uint32_t kFadeColour = 0x2C;        // FadeTask: u8 r, g, b, alpha
constexpr std::uint32_t kLoadingScreenOn = region::mh_loading_screen_on.value_or(0); // FileSys: u8, the "Now Loading" screen is drawn
constexpr unsigned kFastTransitionFrames = 150;    // at most for one screen (5 s of the game's time): never run away
// Some loadings (the kitchen, the farm, the hall) first wait for the music to stop, about half a second on the sound
// threads' own clock. Frames that follow each other at once used up the whole allowance there, and the loading itself
// then went at 30 a second: in the village the frames keep a few milliseconds apart, with room for that wait.
constexpr unsigned kFastVillageFrames = 600;
constexpr unsigned kFastVillageAtOnce = 40; // the house's doors take 34: they never wait for the music
constexpr std::uint64_t kFastVillageFrameUs = 3000;

// The screen shows nothing of the game: black, or "Now Loading".
bool transition_screen(const psprecomp::GuestMemory &memory) {
    if constexpr (kFastTransitionsMapped) {
        const std::uint32_t files = memory.load32(*region::mh_file_system);
        if (files != 0 && memory.contains(files + kLoadingScreenOn) && memory.load8(files + kLoadingScreenOn) != 0) return true;
        const std::uint32_t fade = memory.load32(*region::mh_fade_task);
        return fade != 0 && memory.contains(fade + kFadeColour + 3) && memory.load32(fade + kFadeState) == kFadeHeld &&
               memory.load32(fade + kFadeColour) == 0xFF000000u;
    }
    return false;
}

// The fades to black (FadeTask state 2) and back (1) take 16 frames each, all of the wait of "Select destination" in the
// village. The hunter already answers the stick behind them, so the game must keep its speed: the fade's own step count
// moves on instead, and it ends in a quarter of the frames. The last step is left to the game, which ends the fade.
constexpr std::uint32_t kFadeFrames = 0x24; // FadeTask: u16, how many frames the fade takes
constexpr std::uint32_t kFadeStep = 0x26;   // FadeTask: u16, the frames done
constexpr std::uint16_t kFadeStepsSkipped = 3;
void shorten_black_fade(Transitions &t, psprecomp::GuestMemory &memory) {
    if constexpr (kFastTransitionsMapped) {
        std::uint32_t &seen_state = t.fade_state;
        std::uint16_t &seen_step = t.fade_step;
        const std::uint32_t fade = memory.load32(*region::mh_fade_task);
        if (fade == 0 || !memory.contains(fade + kFadeColour + 3)) return;
        const std::uint32_t state = memory.load32(fade + kFadeState);
        if ((state != 1 && state != 2) || (memory.load32(fade + kFadeColour) & 0x00FFFFFFu) != 0) {
            seen_state = 0;
            return;
        }
        const std::uint16_t frames = memory.load16(fade + kFadeFrames), step = memory.load16(fade + kFadeStep);
        if (state == seen_state && step == seen_step) return; // the same frame: the scheduler polls many times in one
        seen_state = state;
        seen_step = step;
        if (frames < 2 || step == 0 || step + 1 >= frames) return;
        seen_step = static_cast<std::uint16_t>(std::min<unsigned>(step + kFadeStepsSkipped, frames - 1u));
        memory.store16(fade + kFadeStep, seen_step);
    }
}

// How long each covered screen lasted, in real time, for game.log: "[transition] quest 0.42 s, 38 frames hurried".
void log_transition(Runtime &rt, bool covered, const char *place, bool online, unsigned hurried) {
    using Clock = std::chrono::steady_clock;
    Transitions &t = rt.state<Transitions>();
    auto &since = t.since;
    const char *&where = t.where;
    bool &with_others = t.with_others;
    unsigned &hurried_frames = t.hurried_frames;
    const std::atomic<bool> &on = t.on;
    if (covered) {
        if (!since) {
            since = Clock::now();
            hurried_frames = 0;
        }
        where = place;
        with_others = online;
        hurried_frames = std::max(hurried_frames, hurried);
    } else if (since) {
        const double seconds = std::chrono::duration<double>(Clock::now() - *since).count();
        since.reset();
        std::fprintf(stderr, "[transition] t=%.2f s, %s%s: covered %.2f s, %u frames hurried (option %s)\n",
                     static_cast<double>(rt.now_us()) / 1e6, where, with_others ? " online" : "", seconds, hurried_frames,
                     on.load() ? "on" : "off");
    }
}

bool village_overlay_at(const Runtime &rt, std::uint32_t address);
bool quest_overlay_at(const Runtime &rt, std::uint32_t address);
bool training_overlay_at(const Runtime &rt, std::uint32_t address);

// The scheduler's idle poll: every thread waits.
bool hurry_transition([[maybe_unused]] Runtime &rt) {
    if constexpr (kFastTransitionsMapped) {
        Transitions &t = rt.state<Transitions>();
        unsigned &frames = t.frames;
        psprecomp::GuestMemory &memory = rt.memory();
        if (static const bool trace = std::getenv("MHF_TRANSITION_TRACE") != nullptr; trace) { // research: the fade's state
            std::array<std::uint32_t, 8> &last = t.traced;
            const std::uint32_t fade = memory.load32(*region::mh_fade_task), files = memory.load32(*region::mh_file_system);
            std::array<std::uint32_t, 8> now{};
            if (fade != 0 && memory.contains(fade + 0x40)) for (std::uint32_t i = 0; i < 6; ++i) now[i] = memory.load32(fade + 0x18 + 4 * i);
            if (files != 0 && memory.contains(files + kLoadingScreenOn)) now[6] = memory.load8(files + kLoadingScreenOn);
            if (now != last) {
                last = now;
                std::fprintf(stderr, "[fade] t=%.3f +18 %08X %08X %08X %08X %08X %08X loading %u\n",
                             static_cast<double>(rt.now_us()) / 1e6, now[0], now[1], now[2], now[3], now[4], now[5], now[6]);
            }
        }
        const bool covered = transition_screen(memory);
        if (mhf::psp::gpu::LateFlips::on()) {
            const std::uint32_t fade = memory.load32(*region::mh_fade_task);
            const bool there = fade != 0 && memory.contains(fade + kFadeColour + 3) && memory.load32(fade + kFadeState) != 0;
            mhf::psp::gpu::LateFlips::screen(covered, there ? memory.load8(fade + kFadeColour + 3) : 0);
        }
        const bool village = village_overlay_at(rt, *region::mh_task_overlay_code) ||
                             training_overlay_at(rt, *region::mh_task_overlay_code);
        if (!covered) {
            if (village && t.on.load() && !rt.adhoc_in_hall()) shorten_black_fade(t, memory);
            log_transition(rt, false, "", false, 0);
            frames = 0;
            return false;
        }
        const bool quest = !village && quest_overlay_at(rt, *region::mh_task_overlay_code);
        const bool online = rt.adhoc_in_hall();
        log_transition(rt, true, village ? "village" : quest ? "quest" : "other", online, frames);
        if (!t.on.load()) return false;
        // Other players see this one's frames: never with them.
        if ((!village && !quest) || online) {
            frames = 0;
            return false;
        }
        if (frames >= (quest ? kFastTransitionFrames : kFastVillageFrames)) return false;
        // Each frame also waits for a vblank of its own, after its drawing.
        if (memory.load8(*region::mh_frame_started) != 0) return rt.wake_vblank_waiters();
        std::uint64_t &last_frame = t.last_frame;
        const std::uint64_t now = rt.now_us();
        if (!quest && frames >= kFastVillageAtOnce && now - last_frame < kFastVillageFrameUs) return false;
        last_frame = now;
        ++frames;
        memory.store32(*region::mh_frame_vblanks, 1);
        rt.run_vblank_handlers();
        return memory.load8(*region::mh_frame_started) != 0;
    }
    return false;
}

void on_supply_box_update(Runtime &rt, Context &ctx) {
    if (!rt.state<Switches>().fast_supply_box.load()) return;
    const std::uint32_t cooldown = ctx.gpr[5] + kPlayerSupplyBoxCooldown;
    if (rt.memory().contains(cooldown) && rt.memory().load8(cooldown) > kFastSupplyBoxFrames) {
        rt.memory().store8(cooldown, kFastSupplyBoxFrames);
    }
}

// --smithy-browse. The smithy's lists ignore the d-pad while the R panel (the materials) or the Info panel is open; the
// region map's [patches] take those tests away, so the cursor moves under the panel. The R panel reads the item under
// the cursor every frame, but the Info panel is built once, when the player opens it: after a move it is built again.
constexpr const char *kSmithyBrowsePatches[] = {
    "mh_smithy_create_requires_blocks_up_down",  "mh_smithy_create_requires_blocks_paging",
    "mh_smithy_create_info_blocks_up_down",      "mh_smithy_improve_requires_blocks_up_down",
    "mh_smithy_improve_info_blocks_up_down",     "mh_smithy_decoration_requires_blocks_up_down",
    "mh_smithy_decoration_requires_blocks_paging",
};
constexpr bool kSmithyBrowseMapped = region::mh_smithy_create_info_setup && region::mh_smithy_improve_info_setup;
constexpr std::uint32_t kSmithyListInfoLevel = 0x22; // u8 in the list: 0 the list alone, 1 Info, 2 its skill page
constexpr std::uint32_t kSmithyListCursor = 0x3C;    // s16 in the list: the highlighted row
constexpr std::uint32_t kSmithyListInfoPage = 0x36;  // s16 in the list: the Info page shown (left/right)
constexpr std::uint32_t kSmithyListInfoPages = 0x38; // u8 in the list: how many pages Info has, set when it is built

struct SmithyInfoState {
    std::uint32_t list = 0;
    std::int16_t cursor = 0;
};

// The hooked smithy functions start functions in other overlays too: only the village overlay's are the smithy's.
bool village_overlay_at(const Runtime &rt, std::uint32_t address) {
    const mhf::psp::Program *overlay = rt.active_overlay_at(address);
    return overlay != nullptr && std::string_view(overlay->name).ends_with("_ovl_lobby_task");
}

// The same for a quest's overlay, which takes the village's place in memory.
bool quest_overlay_at(const Runtime &rt, std::uint32_t address) {
    const mhf::psp::Program *overlay = rt.active_overlay_at(address);
    return overlay != nullptr && std::string_view(overlay->name).ends_with("_ovl_game_task");
}

// The same for the Training School's menu.
bool training_overlay_at(const Runtime &rt, std::uint32_t address) {
    const mhf::psp::Program *overlay = rt.active_overlay_at(address);
    return overlay != nullptr && std::string_view(overlay->name).ends_with("_ovl_arcade_task");
}

// When Info is open and the cursor has moved since the panel was built, build it again with the game's own function
// `setup`, on the page the player was reading (the game builds it on the first page).
void refresh_smithy_info(Runtime &rt, Context &ctx, std::uint32_t list, std::uint32_t setup, SmithyInfoState &seen) {
    psprecomp::GuestMemory &memory = rt.memory();
    const auto cursor = static_cast<std::int16_t>(memory.load16(list + kSmithyListCursor));
    if (memory.load8(list + kSmithyListInfoLevel) == 0 || list != seen.list) {
        seen = {list, cursor};
        return;
    }
    if (cursor == seen.cursor) return;
    seen.cursor = cursor;
    const std::uint16_t page = memory.load16(list + kSmithyListInfoPage);
    Context call = ctx;
    rt.call(call, setup);
    if (page < memory.load8(list + kSmithyListInfoPages)) memory.store16(list + kSmithyListInfoPage, page);
}

// --smithy-layout (needs --smithy-browse). While Info is open: Info in the left column, where the weapon model, its box,
// the question box and the help bar were (all moved off screen; the model is drawn into an empty rectangle); the list
// stays visible on the right (a patch), with the materials panel under it without its item header (both panels are
// drawn: on_smithy_panel_draw); left/right pages the list (a patch) and the left stick turns Info's pages. Everything
// is the game's own tables, changed when Info opens and put back when it closes.
constexpr const char *kSmithyLayoutPatches[] = {"mh_smithy_list_hidden_with_info",
                                                "mh_smithy_create_info_takes_left_right"};
constexpr bool kSmithyLayoutMapped = kSmithyBrowseMapped && region::mh_smithy_panel_layout &&
                                     region::mh_smithy_side_layout && region::mh_smithy_question_box &&
                                     region::mh_smithy_skill_info_hint && region::mh_smithy_model_scissor &&
                                     region::mh_smithy_panel_draw_entry && region::mh_pad_input;
constexpr std::uint32_t kSmithyListFlags = 0x4C;        // u32 in the list: 0x20 while the materials panel is open
constexpr std::uint32_t kSmithyMaterialsOpen = 0x20u;

struct SmithyLayoutWrite {
    std::uint32_t address;
    std::uint16_t value;
};

std::vector<SmithyLayoutWrite> smithy_layout_writes() {
    if constexpr (!kSmithyLayoutMapped) {
        return {};
    } else {
        constexpr std::uint16_t kOffScreen = 600; // x past the 480-pixel screen
        const std::uint32_t panel = *region::mh_smithy_panel_layout, side = *region::mh_smithy_side_layout;
        const std::uint32_t question = *region::mh_smithy_question_box, hint = *region::mh_smithy_skill_info_hint;
        const std::uint32_t model = *region::mh_smithy_model_scissor;
        const auto pair = [](std::uint32_t table, std::uint32_t entry) { return table + entry * 4u; };
        return {
            {pair(panel, 10), 0},              // Info: the left column
            {pair(panel, 11) + 2, 180},        // materials: under the list's last row...
            {pair(panel, 12) + 2, 76},         // ...down to the list's bottom frame
            {pair(panel, 13), kOffScreen},     // materials: no item icon...
            {pair(panel, 14), kOffScreen},     // ...nor name
            {pair(panel, 15) + 2, 6},          // the first material row at the top
            {pair(panel, 17), 0},              // the list is not darkened under the materials
            {pair(panel, 17) + 2, 0},
            {pair(side, 0), kOffScreen},       // the weapon model's box
            {pair(side, 2), kOffScreen},       // the text in it (the Japanese release shows the model on SELECT)
            {pair(side, 3), kOffScreen},       // the help bar (zoom, turn the model)
            {question, kOffScreen},            // the question box...
            {question + 0xCu, kOffScreen},     // ...and its text
            {hint, 460},                       // the Skill Info hint ends under the list's right edge
            {hint + 2, 257},
            {model, 1},                        // the weapon model is drawn into an empty rectangle
            {model + 2, 1},
            {model + 4, 0},
            {model + 6, 0},
        };
    }
}

struct SmithyLayoutState {
    bool applied = false;
    std::vector<std::uint16_t> saved;
    bool stick_armed = true;
};

struct Smithy {
    bool layout = false; // --smithy-layout
    SmithyInfoState create_info, improve_info;
    SmithyLayoutState layout_state;
    bool drawing_materials = false; // on_smithy_panel_draw is drawing the materials panel
};

void update_smithy_layout(Runtime &rt, bool info_open) {
    static const std::vector<SmithyLayoutWrite> writes = smithy_layout_writes(); // the same for every game
    psprecomp::GuestMemory &memory = rt.memory();
    SmithyLayoutState &state = rt.state<Smithy>().layout_state;
    if (info_open && !state.applied) {
        state.saved.clear();
        for (const auto &w : writes) {
            if (!memory.contains(w.address, 2)) return;
            state.saved.push_back(memory.load16(w.address));
        }
        for (const auto &w : writes) memory.store16(w.address, w.value);
        state.applied = true;
    } else if (!info_open && state.applied) {
        // Put the game's values back, unless the overlay was loaded again meanwhile (then they are fresh already).
        const bool ours = std::ranges::all_of(writes, [&](const SmithyLayoutWrite &w) {
            return memory.load16(w.address) == w.value;
        });
        if (ours) {
            for (std::size_t i = 0; i < writes.size(); ++i) memory.store16(writes[i].address, state.saved[i]);
        }
        state.applied = false;
    }
}

// The left stick turns Info's pages, one per push (the d-pad's left/right pages the list).
void page_smithy_info_with_stick(Runtime &rt, std::uint32_t list) {
    const int x = static_cast<int>(mhf::psp::controller_state(rt).lx) - 128;
    SmithyLayoutState &state = rt.state<Smithy>().layout_state;
    if (std::abs(x) < 40) {
        state.stick_armed = true;
        return;
    }
    if (!state.stick_armed || std::abs(x) < 80) return;
    state.stick_armed = false;
    psprecomp::GuestMemory &memory = rt.memory();
    const unsigned pages = memory.load8(list + kSmithyListInfoPages);
    if (pages < 2) return;
    const unsigned page = memory.load16(list + kSmithyListInfoPage) % pages;
    memory.store16(list + kSmithyListInfoPage, static_cast<std::uint16_t>(x > 0 ? (page + 1) % pages : (page + pages - 1) % pages));
}

// On entry to a smithy list's per-frame function (List* in a0).
void on_smithy_list_update(Runtime &rt, Context &ctx, std::uint32_t setup, SmithyInfoState &seen) {
    if (!village_overlay_at(rt, setup)) return;
    const std::uint32_t list = ctx.gpr[4];
    if (!rt.memory().contains(list, kSmithyListFlags + 4)) return;
    refresh_smithy_info(rt, ctx, list, setup, seen);
    if (!rt.state<Smithy>().layout) return;
    // Info only: its skill page (X again) keeps the game's own layout.
    const bool info_open = rt.memory().load8(list + kSmithyListInfoLevel) == 1;
    update_smithy_layout(rt, info_open);
    if (info_open) page_smithy_info_with_stick(rt, list);
}

void on_smithy_create_list_update(Runtime &rt, Context &ctx) {
    if constexpr (kSmithyBrowseMapped) on_smithy_list_update(rt, ctx, *region::mh_smithy_create_info_setup, rt.state<Smithy>().create_info);
}

void on_smithy_improve_list_update(Runtime &rt, Context &ctx) {
    if constexpr (kSmithyBrowseMapped) on_smithy_list_update(rt, ctx, *region::mh_smithy_improve_info_setup, rt.state<Smithy>().improve_info);
}

// Hook on mh_smithy_model_update(Model*): the left stick turns Info's pages while the layout is on, so the hidden weapon
// model must not turn with it (it would come back turned): the stick reads as centred for the model.
void on_smithy_model_update(Runtime &rt, Context &) {
    if constexpr (kSmithyLayoutMapped) {
        if (!rt.state<Smithy>().layout_state.applied || !village_overlay_at(rt, *region::mh_smithy_panel_layout)) return;
        psprecomp::GuestMemory &memory = rt.memory();
        const std::uint32_t pad = memory.load32(*region::mh_pad_input);
        if (!memory.contains(pad, 5)) return;
        memory.store8(pad + 2, std::uint8_t{0});
        memory.store8(pad + 4, std::uint8_t{0});
    } else {
        (void)rt;
    }
}

// Hook on mh_smithy_panel_draw(List*): the game draws the materials panel or Info, never both. With the layout on and
// Info open, draw the materials first (the same function with the materials flag set for the call), then let it draw
// Info as usual.
void on_smithy_panel_draw(Runtime &rt, Context &ctx) {
    if constexpr (kSmithyLayoutMapped) {
        Smithy &smithy = rt.state<Smithy>();
        if (smithy.drawing_materials || !smithy.layout_state.applied) return;
        if (!village_overlay_at(rt, *region::mh_smithy_panel_layout)) return;
        const std::uint32_t list = ctx.gpr[4];
        psprecomp::GuestMemory &memory = rt.memory();
        if (!memory.contains(list, kSmithyListFlags + 4) || memory.load8(list + kSmithyListInfoLevel) != 1) return;
        const std::uint32_t flags = memory.load32(list + kSmithyListFlags);
        if ((flags & kSmithyMaterialsOpen) != 0) return;
        memory.store32(list + kSmithyListFlags, flags | kSmithyMaterialsOpen);
        smithy.drawing_materials = true;
        Context call = ctx;
        rt.call(call, *region::mh_smithy_panel_draw_entry);
        smithy.drawing_materials = false;
        memory.store32(list + kSmithyListFlags, flags);
    } else {
        (void)rt;
        (void)ctx;
    }
}

// --analog-camera. The game turns its camera with the d-pad by a fixed amount per frame and tilts it in five steps (a
// level 0-4 that picks one of five presets: where the eye sits and what it looks at). The region map's call patches
// run inside that d-pad code, so the right stick turns and tilts the camera by how far it is pushed exactly where the
// d-pad works. The offsets are the camera's (s4) and its tilt state's (s0) in that code. With --mouse-camera the mouse
// turns and tilts it the same way, its motion in a frame standing for a push (kMousePixelsPerPush).
constexpr int kRegV1 = 3, kRegA0 = 4, kRegA1 = 5, kRegS0 = 16, kRegS4 = 20;
constexpr std::uint32_t kCameraFov = 0x64;          // f32 in the camera: the field of view, set from the tilt level
constexpr std::uint32_t kCameraPresetTable = 0x6C;  // u32 in the camera: the presets (the area's own, or the default)
constexpr std::uint32_t kCameraPreset = 0x70;       // u32 in the camera: the preset the camera moves to
constexpr std::uint32_t kCameraButtons = 0x84;      // u16 in the camera: the buttons held, copied from the pad each frame
constexpr std::uint32_t kTiltLevel = 0x14;          // u8 in the tilt state: 0 (from above) to 4 (from below)
// --data-install-from-disc. The game reads its installed files, and shows weapons and armor in the menus at once instead of
// after a button, while its option "Data Install" is on: a u8 among the options in GameSys (0x6ADD8), which a save brings
// with it and the game's own install turns on (found 2026-12-28 in the US executable; the EU one has it at the same place).
// The disc stands in for the files (RuntimeOptions::data_install_from_disc), so the option is held on. With mods there is no
// data install (docs/23-mods.md): it is held off, or a save from a time without them would greet with an error message.
// So it is once the game refused a file (a changed disc image): it turns the option off itself, with a message.
constexpr std::uint32_t kGameSysDataInstall = 0x6ADDE;
void keep_data_install_option(Runtime &rt) {
    if constexpr (region::mh_game_sys.has_value()) {
        if (!rt.state<Switches>().data_install_from_disc) return;
        auto &memory = rt.memory();
        const std::uint32_t sys = memory.load32(*region::mh_game_sys), option = sys + kGameSysDataInstall;
        if (sys == 0 || !memory.contains(option)) return;
        const std::uint8_t now = memory.load8(option);
        const auto use = mhf::psp::data_install_use(rt, now != 0);
        if (use == mhf::psp::DataInstallUse::MemoryStick) return; // the player's own install counts, if there is one
        const std::uint8_t wanted = use == mhf::psp::DataInstallUse::Disc ? 1 : 0;
        if (now != wanted) memory.store8(option, wanted);
    }
}

// The game menu without the rows that have no use here (game_menu.hpp). DATA INSTALL goes while the disc stands in for the
// files: it would copy what is not needed, and nothing of it is kept (docs/05-runtime-hle.md). It stays without
// --data-install-from-disc, with mods, and with a disc whose files the game refused. DOWNLOAD (--hide-download) is a browser
// for a server of Capcom's that is gone, and the game never reaches the internet here (hle_net.cpp).
constexpr std::uint32_t kGameSysGameMenuRow = 0x498; // u32 in GameSys: the game menu's cursor
void on_game_menu_opened(Runtime &rt, Context &) {
    if constexpr (region::mh_game_sys.has_value()) {
        auto &memory = rt.memory();
        const std::uint32_t row = memory.load32(*region::mh_game_sys) + kGameSysGameMenuRow, now = memory.load32(row);
        const bool disc = mhf::psp::data_install_use(rt, true) == mhf::psp::DataInstallUse::Disc;
        const std::uint32_t wanted = rt.state<mhf::mhfu::GameMenu>().opened(rt.state<Switches>().hide_download, disc, now);
        if (now != wanted) memory.store32(row, wanted);
    }
}
void on_game_menu_up(Runtime &rt, Context &ctx) { ctx.gpr[3] = rt.state<mhf::mhfu::GameMenu>().up(ctx.gpr[3] + 1u); }     // v1
void on_game_menu_down(Runtime &rt, Context &ctx) { ctx.gpr[3] = rt.state<mhf::mhfu::GameMenu>().down(ctx.gpr[3] - 1u); } // v1
void on_game_menu_drawn(Runtime &rt, Context &ctx) {
    const std::uint32_t skipped = rt.state<mhf::mhfu::GameMenu>().skipped(ctx.gpr[18]);
    ctx.gpr[18] += skipped;      // s2
    ctx.gpr[17] += 2u * skipped; // s1
}

constexpr std::uint32_t kGameSysCameraSetting = 0x6ADE1; // u8 in GameSys: the camera setting, not 0 reverses the tilt
constexpr std::uint32_t kPresetSize = 0x20;         // 8 floats: the eye's offset (y, back) and the target's (y)
constexpr std::size_t kEyeY = 1, kEyeBack = 2, kTargetY = 5; // floats of a preset
constexpr float kFovLevel0 = std::bit_cast<float>(0x3F75BE0Bu); // the field of view the game sets at level 0 (55 degrees)
constexpr float kFovOther = std::bit_cast<float>(0x3F5F66F3u);  // and at levels 1-4 (50 degrees)
constexpr int kTiltLevels = 5;
// The stick tilts along a curve through the views of levels 0, 2, 3 and 4. Level 1 is a close-up: tilting through it
// would zoom in and out again, so the curve leaves it out (the d-pad still steps to it). Above the default view (level
// 2) the camera keeps that view's distance and field of view, so it only turns to look down: level 0's angle at the top.
constexpr std::array<int, 4> kTiltCurveLevels{0, 2, 3, 4};
constexpr float kStickDeadZone = 0.15f;
constexpr float kTiltPerFrame = 0.0384f; // radians at a full push (2.2 degrees): the whole range (about 62) in 28 frames
// The mouse's motion in one frame that counts as a full push of the stick, at 100% (pointer units), and the most a frame
// may count for (a fling past it turns no faster).
constexpr float kMousePixelsPerPush = 24.0f;
constexpr float kMouseMostPush = 8.0f;

// How far a stick axis is pushed past the dead zone, 0 to 1.
float stick_push(float axis) {
    const float push = (std::abs(axis) - kStickDeadZone) / (1.0f - kStickDeadZone);
    return std::clamp(push, 0.0f, 1.0f);
}

// The preset a tilt level picks: level 0 the table's sixth entry, levels 1-4 its second to fifth.
std::uint32_t tilt_preset(std::uint32_t table, int level) {
    return level == 0 ? table + 5u * kPresetSize : table + static_cast<std::uint32_t>(level) * kPresetSize;
}

// The eye's offset from what it looks at, and the angle it looks down at (negative: up).
struct CameraView {
    std::array<float, kPresetSize / 4> preset{};
    float fov{};
    [[nodiscard]] float rise() const { return preset[kEyeY] - preset[kTargetY]; }
    [[nodiscard]] float pitch() const { return std::atan2(rise(), preset[kEyeBack]); }
};

// The analog camera's switches, and what its hooks carry from one to the next and from frame to frame.
struct AnalogCamera {
    std::atomic<bool> on{false};          // --analog-camera, or the in-game menu while playing
    std::atomic<float> turn_speed{1.0f};  // --analog-camera-turn-speed: a full push turns this many times as fast as the d-pad
    bool turn_from_mouse = false;         // this frame's turn push is the mouse's
    std::atomic<float> tilt_speed{1.0f};  // --analog-camera-tilt-speed: scales kTiltPerFrame
    std::atomic<bool> mouse{false};       // --mouse-camera: the mouse turns and tilts the camera too (the analog camera's hooks)
    std::atomic<float> mouse_speed{1.0f}; // --mouse-camera-speed: scales kMousePixelsPerPush's push
    bool mouse_known = false;             // the mouse's motion has been read once
    double mouse_last_x = 0.0, mouse_last_y = 0.0; // where its added-up motion stood at the last read
    float mouse_dx = 0.0f, mouse_dy = 0.0f; // its motion this frame, 0 when the camera does not have the pad
    float turn_rest = 0.0f;               // the part of a mouse turn too small for this frame, carried to the next
    bool has_pad = false;                 // the camera got the whole pad this frame (no menu or scene has it)
    float turn_push = 0.0f;               // the stick's push for this frame's turn, 0 when the stick is not turning
    bool tilt_known = false;
    int tilt_level = 0;                   // the level the tilt last saw or set: when the game's differs, the d-pad stepped
    bool stick_tilted = false;            // the stick has tilted since that d-pad step: the curve holds the camera, not a level
    float tilt_pitch = 0.0f;              // where on the curve, as the angle the camera looks down at
    std::optional<std::uint32_t> tilt_preset_block; // where the curve's preset is written
    float fov_level0 = kFovLevel0;        // the field of view the game last set at level 0, and at levels 1-4
    float fov_other = kFovOther;
    std::atomic<float> aim_speed{1.0f};   // --analog-aim-speed: a full push moves the aim this many times as fast as the d-pad
    float aim_turn_rest = 0.0f, aim_raise_rest = 0.0f; // move_aim's steps too small for a frame, carried over
};

// The camera has copied this frame's buttons from the pad (into s0, its button copy): a0 is 1 when it took them all.
// Otherwise a menu or a scene has the pad (the camera keeps only L, or nothing), and the stick leaves the camera alone
// too. The right stick presses the d-pad as well (bowgun aiming reads it), but the camera takes only the d-pad's own
// presses: a quick push would step its tilt level.
// Aiming a bowgun or a bow does not move the camera: the d-pad turns the hunter's aim (the camera follows it) by 576 a
// frame and raises or lowers it by 5 a frame, from -100 to 100 (measured 2026-11-11, EU). While the hunter aims, the
// camera does not take the whole pad (a0 is 0 in the camera's hook): the mouse and the stick then move the aim (upstream,
// 2026-12-30, EU), a frame's motion of kMousePixelsPerPush or a full push counting as a frame of the d-pad. A menu takes
// the pad from the camera too, so a bow counts only while none is open.
constexpr std::uint32_t kGameSysPlayerSlot = 0x28;      // u8 in GameSys: the player slot this machine plays
constexpr std::uint32_t kPlayerManagerPlayers = 0x0C;   // Player*[6] in the PlayerManager, by player slot
constexpr std::uint32_t kPlayerAimYaw = 0x1F4;          // u16 in the Player: where the hunter faces and aims
constexpr std::uint32_t kPlayerAimYawCopy = 0x320;      // u16: its copy, kept equal while aiming
constexpr std::uint32_t kPlayerAimScope = 0x564;        // u8: not 0 while a bowgun aims
constexpr std::uint32_t kPlayerAimHeight = 0x67E;       // s8: the aim's height, -100 (down) to 100 (up)
constexpr float kAimTurnPerPush = 576.0f, kAimRaisePerPush = 5.0f;
constexpr int kAimHeightMost = 100;

// The Player of the hunter on this machine, 0 when there is none (horn_songs.cpp local_player).
std::uint32_t local_player(const psprecomp::GuestMemory &memory) {
    if constexpr (region::mh_game_sys.has_value() && region::mh_player_manager.has_value()) {
        const std::uint32_t sys = memory.load32(*region::mh_game_sys), manager = memory.load32(*region::mh_player_manager);
        if (!memory.contains(sys + kGameSysPlayerSlot) || !memory.contains(manager + kPlayerManagerPlayers, 24)) return 0;
        const std::uint32_t slot = memory.load8(sys + kGameSysPlayerSlot);
        if (slot >= 6) return 0;
        const std::uint32_t player = memory.load32(manager + kPlayerManagerPlayers + slot * 4);
        return memory.contains(player, 0x11B1) ? player : 0;
    } else {
        (void)memory;
        return 0;
    }
}

// Debugging (MHF_ARENA=<times>): the first large monster shows each of its attacks and walks (groups 3 and 1) that many times. Only
// those it has begun by itself: when it begins one it has shown often enough, it does the one shown least instead. With
// MHF_RUN_NOTE each action is measured ([arena] lines, test_action.hpp).
void show_monster_moves(Runtime &rt, unsigned times) {
    if constexpr (region::mh_large_monsters.has_value()) {
        static thread_local std::map<std::uint32_t, unsigned> &shown = *new std::map<std::uint32_t, unsigned>; // by monster, step and group
        static thread_local std::uint32_t last = 0;
        auto &m = rt.memory();
        const std::uint32_t e = m.contains(*region::mh_large_monsters, 4) ? m.load32(*region::mh_large_monsters) : 0;
        if (e == 0 || !m.contains(e, 0x420)) {
            last = 0;
            mhf::psp::test_action = 0;
            return;
        }
        const std::uint32_t kind = std::uint32_t{m.load8(e + 0x1E8)} << 16;
        std::uint32_t action = kind | m.load16(e + 0x298);
        const std::uint32_t group = action & 255u;
        if (action != last && (group == 1 || group == 3)) {
            unsigned &own = shown[action]; // (a new one is 0)
            if (own >= times) {
                auto least = shown.end();
                for (auto it = shown.lower_bound(kind); it != shown.end() && (it->first & 0xFF0000u) == kind; ++it)
                    if ((it->first & 255u) == group && (least == shown.end() || it->second < least->second)) least = it;
                if (least != shown.end() && least->second < own) {
                    action = least->first;
                    m.store8(e + 0x298, static_cast<std::uint8_t>(action));
                    m.store8(e + 0x299, static_cast<std::uint8_t>(action >> 8));
                    for (std::uint32_t at = 0x1D5; at <= 0x1D7; ++at) m.store8(e + at, std::uint8_t{0});
                }
            }
            if (++shown[action] == 1) {
                std::fprintf(stderr, "[arena] %.2f s monster %u: action %u/%u is new, %zu seen\n", static_cast<double>(rt.now_us()) / 1e6,
                             kind >> 16, action & 255u, action >> 8 & 255u, shown.size());
            }
        }
        last = action;
        mhf::psp::test_action = action;
    }
}

// Debugging (MHF_MONSTER_MOVE=<group>/<step>): the first large monster does this one move again and again, instead of each attack
// (group 3) or walk (group 1) it begins, so that two versions can be compared leap for leap. A step begins as the game begins
// one: the two bytes written and the stages after +0x1D5 cleared (fight_bot.hpp).
void repeat_monster_move(Runtime &rt) {
    if constexpr (region::mh_large_monsters.has_value()) {
        static const std::uint32_t wanted = [] {
            unsigned group = 0, step = 0;
            const char *e = std::getenv("MHF_MONSTER_MOVE");
            return e != nullptr && std::sscanf(e, "%u/%u", &group, &step) == 2 && group < 256 && step < 256 ? group | step << 8 : 0u;
        }();
        static const unsigned arena = std::getenv("MHF_ARENA") != nullptr ? static_cast<unsigned>(std::atoi(std::getenv("MHF_ARENA"))) : 0u;
        if (arena != 0) return show_monster_moves(rt, arena);
        if (wanted == 0) return;
        static thread_local std::uint32_t last = 0;
        auto &m = rt.memory();
        const std::uint32_t e = m.contains(*region::mh_large_monsters, 4) ? m.load32(*region::mh_large_monsters) : 0;
        if (e == 0 || !m.contains(e, 0x420)) return;
        const std::uint32_t action = m.load16(e + 0x298);
        if (action != last && action != wanted && ((action & 255u) == 1 || (action & 255u) == 3)) {
            m.store8(e + 0x298, static_cast<std::uint8_t>(wanted));
            m.store8(e + 0x299, static_cast<std::uint8_t>(wanted >> 8));
            for (std::uint32_t at = 0x1D5; at <= 0x1D7; ++at) m.store8(e + at, std::uint8_t{0});
            std::fprintf(stderr, "[move] %.2f s action %u/%u made %u/%u\n", static_cast<double>(rt.now_us()) / 1e6, action & 255u, action >> 8, wanted & 255u, wanted >> 8);
        }
        last = m.load16(e + 0x298);
    }
}

// Debugging (MHF_RUMBLE_LOG=1): each action a large monster begins, and what the hunter does then.
void trace_monster_actions(Runtime &rt, std::uint32_t hunter) {
    if constexpr (region::mh_large_monsters.has_value()) {
        static thread_local std::array<std::uint32_t, 3> last{};
        const auto &m = rt.memory();
        for (std::uint32_t i = 0; i < last.size(); ++i) {
            const std::uint32_t at = *region::mh_large_monsters + i * 4;
            const std::uint32_t e = m.contains(at, 4) ? m.load32(at) : 0;
            if (e == 0 || !m.contains(e, 0x420)) continue;
            const std::uint32_t action = m.load16(e + 0x298);
            if (action == last[i]) continue;
            last[i] = action;
            std::fprintf(stderr, "[rumble] %.2f s monster %u kind %u action %u/%u, hunter %u/%u\n", static_cast<double>(rt.now_us()) / 1e6, i,
                         m.load8(e + 0x1E8), action & 255u, action >> 8, m.load8(hunter + 0x298), m.load8(hunter + 0x299));
        }
    }
}

// Debugging (MHF_RUMBLE_LOG=1): each of the hunter's actions that is a monster's doing (group 2), how long it lasts, and
// what the monsters do as it begins: which steps are a roar, wind or a tremor.
void trace_hunter_action(Runtime &rt, std::uint32_t hunter) {
    if constexpr (region::mh_large_monsters.has_value()) {
        static thread_local std::uint32_t last = 0;
        static thread_local double since = 0.0;
        const auto &m = rt.memory();
        const std::uint32_t action = m.load16(hunter + 0x298);
        if (action == last) return;
        const double now = static_cast<double>(rt.now_us()) / 1e6;
        if ((last & 255u) == 2) std::fprintf(stderr, "[rumble] %.2f s held 2/%u for %.2f s\n", now, last >> 8, now - since);
        last = action, since = now;
        if ((action & 255u) != 2) return;
        std::fprintf(stderr, "[rumble] %.2f s hold 2/%u begins, health %d;", now, action >> 8, static_cast<std::int16_t>(m.load16(hunter + 0x2E4)));
        for (std::uint32_t i = 0; i < 3; ++i) {
            const std::uint32_t at = *region::mh_large_monsters + i * 4;
            const std::uint32_t e = m.contains(at, 4) ? m.load32(at) : 0;
            if (e != 0 && m.contains(e, 0x420)) std::fprintf(stderr, " kind %u %u/%u", m.load8(e + 0x1E8), m.load8(e + 0x298), m.load8(e + 0x299));
        }
        std::fprintf(stderr, "\n");
    }
}

// Debugging (MHF_TRACE_HUNTER=1): the hunter once per game frame, to compare frame rates (--logic-fps): the logic
// frame, the PSP's clock, the vblank rate, the position, and the first animation layer's frame and speed (+0x90, +0x94),
// the second layer's speed (+0xD4) and the first layer's end (+0x9C).
struct HunterTrace {
    std::uint64_t frames = 0;
};

// Test autopilot for measuring on a console without hands (player 1 only; off unless one of these is set):
// MHF_GOTO="x,z;x,z;@second;..." walks the hunter along waypoints with the left stick (from MHF_GOTO_AT seconds,
// default 60); MHF_TELEPORT="second,x,y,z[,angle];..." puts the hunter there once each (seconds from 1000 count from
// the last waypoint reached); MHF_POSLOG prints the hunter's place every second. The scripted input (--input) can count
// from the arrival too (times from 1000).
void autopilot_frame(Runtime &rt) {
    static const bool on = std::getenv("MHF_GOTO") != nullptr || std::getenv("MHF_TELEPORT") != nullptr ||
                           std::getenv("MHF_POSLOG") != nullptr;
    if (!on || &rt != g_auto_rt) return;
    auto &m = rt.memory();
    const double now = static_cast<double>(rt.now_us()) / 1e6;
    if (const char *e = std::getenv("MHF_GOTO"); e != nullptr) {
        static thread_local std::vector<std::pair<float, float>> &pts = *new std::vector<std::pair<float, float>>;
        static thread_local bool parsed = false;
        static thread_local std::size_t at = 0;
        static thread_local double s_ang = 0; // stick angle, radians, 0 = up
        if (!parsed) {
            parsed = true;
            for (const char *t = e; t != nullptr && *t;) {
                float x = 0, z = 0;
                if (*t == '@') pts.push_back({-1e9f, static_cast<float>(std::atof(t + 1))}); // wait until that second
                else if (std::sscanf(t, "%f,%f", &x, &z) == 2) pts.push_back({x, z});
                t = std::strchr(t, ';');
                if (t) ++t;
            }
        }
        const double start = std::getenv("MHF_GOTO_AT") ? std::atof(std::getenv("MHF_GOTO_AT")) : 60.0;
        const std::uint32_t p = local_player(m);
        g_auto_lx = g_auto_ly = 0;
        static thread_local double cross_until = 0, wait_cross_at = 0;
        g_auto_cross = now < cross_until;
        if (p != 0 && now >= start && at < pts.size()) {
            const float x = std::bit_cast<float>(m.load32(p + 0x200)), z = std::bit_cast<float>(m.load32(p + 0x208));
            if (x == 0.0f && z == 0.0f) return; // the hunter is not placed yet (menus, loading)
            if (pts[at].first < -1e8f) {
                if (now >= pts[at].second) ++at;
                else if (now >= wait_cross_at) { wait_cross_at = now + 1.5; cross_until = now + 0.3; }
            } else {
            const double dx = pts[at].first - x, dz = pts[at].second - z;
            if (dx * dx + dz * dz < 60.0 * 60.0) {
                std::fprintf(stderr, "[goto] %.1f s reached %zu (%.0f %.0f)\n", now, at, x, z);
                if (at + 1 == pts.size()) g_goto_done_at = now;
                if (const char *w = std::getenv("MHF_GOTO_DONE"); w != nullptr && at + 1 == pts.size()) std::fprintf(stderr, "[goto] done\n");
                ++at;
            } else {
                constexpr double kTau = 6.283185307179586;
                static thread_local double check_at = 0, detour_until = 0, detour = 0;
                static thread_local float cx = 0, cz = 0;
                static thread_local int detours = 0;
                if (now >= check_at) {
                    const double moved = std::hypot(x - cx, z - cz);
                    if (check_at != 0 && moved < 40.0 && now >= detour_until) {
                        ++detours;
                        detour = (detours % 2 == 1 ? 1.0 : -1.0) * 1.57;
                        detour_until = now + 1.0 + 0.5 * (detours % 4);
                        std::fprintf(stderr, "[goto] %.1f s stuck at %.0f %.0f, detour %+.0f deg\n", now, x, z, detour * 57.3);
                        if (std::getenv("MHF_GOTO_CROSS") != nullptr) cross_until = now + 0.3;
                    }
                    cx = x; cz = z; check_at = now + 1.0;
                }
                const double want = std::atan2(dx, dz) + (now < detour_until ? detour : 0.0);
                const double have = static_cast<double>(m.load32(p + 0x1F4) & 0xFFFF) / 65536.0 * kTau;
                double err = want - have;
                while (err > kTau / 2) err -= kTau;
                while (err < -kTau / 2) err += kTau;
                s_ang += (std::getenv("MHF_GOTO_SIGN") ? std::atof(std::getenv("MHF_GOTO_SIGN")) : 1.0) * 0.05 * err;
                g_auto_lx = static_cast<int>(std::lround(std::sin(s_ang) * 120.0));
                g_auto_ly = static_cast<int>(std::lround(-std::cos(s_ang) * 120.0));
                if (g_auto_lx == 0) g_auto_lx = 1;
                if (g_auto_ly == 0) g_auto_ly = 1;
            }
            }
        }
    }
    if (std::getenv("MHF_POSLOG") != nullptr) {
        static thread_local double next = 0;
        if (now >= next) {
            next = now + 1.0;
            if (const std::uint32_t p = local_player(m))
                std::fprintf(stderr, "[pos] %.0f %.0f %.0f %.0f ang %u\n", now, std::bit_cast<float>(m.load32(p + 0x200)),
                             std::bit_cast<float>(m.load32(p + 0x204)), std::bit_cast<float>(m.load32(p + 0x208)), m.load32(p + 0x1F4));
        }
    }
    if (const char *e = std::getenv("MHF_TELEPORT"); e != nullptr) {
        int &done = g_teleports_done;
        const char *t = e;
        for (int i = 0; t != nullptr && *t != '\0'; ++i) {
            double at = 0; float x = 0, y = 0, z = 0; int ang = -1;
            if (std::sscanf(t, "%lf,%f,%f,%f,%d", &at, &x, &y, &z, &ang) < 4) break;
            // Times from 1000 count from the hunter's arrival (MHF_GOTO's last point reached), as the scripted input's do.
            if (at >= 1000) {
                if (g_goto_done_at < 0) break;
                at = g_goto_done_at + (at - 1000);
            }
            if (i == done && now >= at) {
                ++done;
                if (const std::uint32_t p = local_player(m)) {
                    m.store32(p + 0x200, std::bit_cast<std::uint32_t>(x));
                    m.store32(p + 0x204, std::bit_cast<std::uint32_t>(y));
                    m.store32(p + 0x208, std::bit_cast<std::uint32_t>(z));
                    if (ang >= 0) m.store32(p + 0x1F4, static_cast<std::uint32_t>(ang));
                    std::fprintf(stderr, "[tp] %.1f s angles %u %u %u\n", now, m.load32(p + 0x1F0), m.load32(p + 0x1F4), m.load32(p + 0x1F8));
                }
            }
            t = std::strchr(t, ';');
            if (t != nullptr) ++t;
        }
    }
}

// Test autopilot, part 2: fights, zone changes and loading without hands, many situations in a few minutes instead of
// one long walk (player 1 only; each is off unless set):
// MHF_QUEST=<quest id> makes the quest board's choice that quest once the player has picked one: the hunter departs
//   on the forced quest (its monsters, goal and time); the board's own texts stay those of the quest picked.
// MHF_GODMODE=1 keeps the hunter's health and stamina full in a quest (filled up at the end of each frame: a hit that
//   takes the hunter to 0 is filled up before the hunter faints, and logged); 2 also raises both to the most a hunter can
//   have (150, 150), for monsters that hit harder than 100; 3 also keeps the word CWCheat's "Invincible" clears at 0.
// MHF_FIGHT=<seconds> fights the quest's large monster that long (game time: logic frames, as MHF_KILL's, so that a
//   slow machine fights as long as the console): the hunter is put next to it when it is far, and the fighting bot
//   (fight_bot.hpp) walks at it, turns to it and swings combos as a player would, with the stick and the buttons. The
//   monster keeps a quarter of its health, so the fight goes on. A monster in another zone is followed there through
//   the zones' exits. MHF_KILL=<seconds> lets it die after that long of fighting (its health becomes 1, the next hit
//   kills it the game's own way; without one in 15 s it dies anyway, counted in the result line); the hunter carves
//   and takes the next. The large monsters are fought one after another, the first that lives. Thrown, dizzy or held
//   by the monster, the hunter is shown so for MHF_FIGHT_SHOW seconds (default 0.5) and then put back on the feet
//   (< 0: never, the stick is shaken instead); MHF_FIGHT_LOG=1 logs the bot's states, 2 also
//   each of the hunter's actions and each change of the buttons. The hunter is put next to the monster only when it
//   stays far (2500, a giant 3500) for 3 s or the hunter is stuck; a body is carved after walking to it.
// MHF_FAIR=1 fights as a player can, without the shortcuts: nothing is written to the game's memory for the fight (no
//   puts, no rewritten exits, no monster health, no ended conditions: a thrown or dizzy hunter is shaken free with the
//   stick and buttons); the hunter walks to the monster and around what stops it (fight_bot_logic.hpp, Walker), and
//   into the exits of the zones on the way to the monster's zone; MHF_KILL is not used, the monster dies by the
//   hunter's hits. Read from memory as before: where the monster is (also in another zone: as a paintball shows it),
//   the hunter's action, the camera. MHF_GODMODE stays on its own (for tests). The result line tells when the hunter
//   first reached a monster, the puts and how often it was stuck.
// MHF_ZONE_HOP=<count> changes zones that many times, one every MHF_ZONE_STAY seconds (default 3), by putting the
//   hunter on an exit of the zone (preferring zones seen least); with MHF_FIGHT the two take turns.
//   MHF_ZONE_WALK=<seconds>: walks to the exit as a player does, around what is in the way, and is put on it only when not
//   there after that long; where the hunter is is logged twice a second ([at]).
//   MHF_ZONE_END=<zone>: once there it stays, the stick and buttons left to MHF_GOTO and --input (small monsters).
// Every MHF_AUTOLOG seconds (default 10) a summary line: zone, health, hits taken, the monster, zones changed; each
// overlay loaded for the first time is logged too ([autotest] new overlay).
constexpr std::uint32_t kObjectPosition = 0x200;     // float x, y, z (the hunter and the monsters alike)
constexpr std::uint32_t kObjectYaw = 0x1F4;          // u16 (in a u32): where it faces
constexpr std::uint32_t kObjectArea = 0x29A;         // u16: the zone (stage) it is in (gathering.cpp kPlayerArea)
constexpr std::uint32_t kObjectHealth = 0x2E4;       // s16 (CWCheat "HP Display" for ULUS10391 reads it for monsters)
constexpr std::uint32_t kObjectHealthRed = 0x41C;    // s16: the hunter's health that can still come back
constexpr std::uint32_t kObjectHealthMost = 0x41E;   // s16
constexpr std::uint32_t kMonsterKind = 0x1E8;        // u8: the wiki's monster id
constexpr std::uint32_t kPlayerStamina = 0x55A;      // s16, 3 a point (mh_player_gauge_changed)
constexpr std::uint32_t kPlayerStaminaMost = 0x62E;  // s16
constexpr std::uint32_t kPlayerInvincible = 0x284;  // u16: CWCheat "Invincible" (ULUS10391) keeps it 0
constexpr std::uint32_t kGameSysQuestChoice = 0x6AF12; // u16 in GameSys: the quest the board has chosen (1: none)
// The large monsters, Monster*[3], in game_task.ovl's data, at this distance from where the task overlays load
// (mh_wiki_lobby_overlay_address). Found 2026-12-13 in the US release (0x09C12240, the address CWCheat's "HP Display"
// reads); the European game_task.ovl is the same 0x100 lower, so the distance should hold there too.
constexpr std::uint32_t kTaskLargeMonsters = 0x1B2F40;
constexpr int kHunterMostHealth = 150, kHunterMostStamina = 450;
// The table holds some small monsters too (Blango 80, Anteka 62 health): a large one has at least this much.
constexpr int kLargeHealth = 500;

// A zone's exits. Each zone's overlay ("stageNNN.ovl", its name at +32 of the image) lists them as 52-byte records
// {u32 zone, float x, y, z, float radius, height, u32[3], float arrival x, y, z, u32 yaw} one after another (found
// 2026-12-13 in the Snowy Mountains, US; read the same in the Town). Standing in one starts loading its zone.
struct StageExit {
    std::uint16_t to;
    float x, y, z;
    std::uint32_t at; // the record in the zone's overlay: {u32 zone, x, y, z, radius, height, u32[3], arrival x, y, z, yaw}
    float radius;
};
constexpr std::uint32_t kStageExitSize = 52;

bool stage_exit_at(const psprecomp::GuestMemory &m, std::uint32_t a) {
    if (!m.contains(a, kStageExitSize)) return false;
    const std::uint32_t zone = m.load32(a), yaw = m.load32(a + 48);
    if (zone == 0 || zone >= 0xFF || yaw > 0xFFFF) return false;
    for (std::uint32_t off : {4u, 8u, 12u, 16u, 20u, 36u, 40u, 44u}) {
        const float f = std::bit_cast<float>(m.load32(a + off));
        if (!std::isfinite(f) || std::abs(f) > 1e6f) return false;
    }
    const float radius = std::bit_cast<float>(m.load32(a + 16)), height = std::bit_cast<float>(m.load32(a + 20));
    const auto away = [&](std::uint32_t x, std::uint32_t z) {
        return std::abs(std::bit_cast<float>(m.load32(a + x))) + std::abs(std::bit_cast<float>(m.load32(a + z))) >= 1.0f;
    };
    return radius > 0.0f && radius < 1e4f && height > 0.0f && height < 1e4f && away(4, 12) && away(36, 44);
}

std::vector<StageExit> stage_exits(const psprecomp::GuestMemory &m, std::uint16_t zone) {
    std::vector<StageExit> exits;
    if constexpr (region::mh_overlay_region_bases.has_value()) {
        for (std::uint32_t g = 0; g < 6; ++g) {
            const std::uint32_t base = m.load32(*region::mh_overlay_region_bases + g * 4);
            if (!m.contains(base, 0x2000)) continue;
            // Only the zone's own overlay: right after a change the one before may still be loaded.
            char want[16], name[16] = {};
            std::snprintf(want, sizeof want, "stage%03u.ovl", static_cast<unsigned>(zone));
            for (std::uint32_t i = 0; i + 1 < sizeof name; ++i) name[i] = static_cast<char>(m.load8(base + 32 + i));
            if (std::string_view(name) != want) continue;
            // The list: the longest run of records one after another (what follows it differs from zone to zone).
            std::uint32_t best = 0, best_count = 0;
            for (std::uint32_t a = base + 0x40; a < base + 0x2000 - kStageExitSize; a += 4) {
                std::uint32_t count = 0;
                while (stage_exit_at(m, a + count * kStageExitSize)) ++count;
                if (count > best_count) best = a, best_count = count;
            }
            for (std::uint32_t i = 0; i < best_count; ++i) {
                const std::uint32_t e = best + i * kStageExitSize;
                exits.push_back({static_cast<std::uint16_t>(m.load32(e)), std::bit_cast<float>(m.load32(e + 4)),
                                 std::bit_cast<float>(m.load32(e + 8)), std::bit_cast<float>(m.load32(e + 12)), e,
                                 std::bit_cast<float>(m.load32(e + 16))});
            }
            if (!exits.empty()) return exits;
        }
    } else {
        (void)m;
    }
    return exits;
}

// Each overlay loaded for the first time in this run (its file name, at +32 of the image), with a count: which monsters'
// and zones' code a run has reached (MHF_AUTOLOG lines).
thread_local std::set<std::string> &g_auto_overlays = *new std::set<std::string>;
void autotest_overlay(Runtime &rt, std::uint32_t image) {
    static const bool on = std::getenv("MHF_AUTOLOG") != nullptr || std::getenv("MHF_FIGHT") != nullptr ||
                           std::getenv("MHF_ZONE_HOP") != nullptr || std::getenv("MHF_QUEST") != nullptr;
    if (!on || &rt != g_auto_rt || !rt.memory().contains(image + 32, 16)) return;
    std::string name;
    for (std::uint32_t i = 0; i < 16; ++i) {
        const char c = static_cast<char>(rt.memory().load8(image + 32 + i));
        if (c == '\0') break;
        name += (c >= 32 && c < 127) ? c : '?';
    }
    if (!name.empty() && g_auto_overlays.insert(name).second)
        std::fprintf(stderr, "[autotest] %.1f s new overlay %s (%zu in this run)\n", static_cast<double>(rt.now_us()) / 1e6,
                     name.c_str(), g_auto_overlays.size());
}

std::uint32_t hunter_view_camera(Runtime &rt, std::uint32_t hunter); // below, with the cameras
bool auto_quest_player(); // below, with the way into the quest
void autotest_frame(Runtime &rt) {
    // MHF_QUEST=a,b,c: a chain. Each quest is fought MHF_FIGHT seconds, then abandoned with the presses of MHF_ABANDON
    // (times from then, again every MHF_ABANDON_EVERY seconds until the village; by default the pause menu, right, up,
    // up again (the second page ends with an empty row), abandon, left to yes and confirm; the save question after it
    // gets no: from 10 s on right and confirm every 3 s); back in the village
    // the village part of the scripted input and MHF_TELEPORT run again, MHF_CHAIN_SETTLE seconds (default 5) after the
    // village's task began, for the next; after the last the game ends. Saves a start of the game for each monster.
    static const std::vector<int> quests = [] {
        std::vector<int> out;
        for (const char *t = std::getenv("MHF_QUEST"); t != nullptr && *t != '\0';) {
            out.push_back(std::atoi(t));
            t = std::strchr(t, ',');
            if (t != nullptr) ++t;
        }
        return out;
    }();
    static const bool chain = quests.size() > 1;
    static const double settle = std::getenv("MHF_CHAIN_SETTLE") ? std::atof(std::getenv("MHF_CHAIN_SETTLE")) : 5.0;
    static thread_local std::size_t round = 0;
    if (chain && g_abandon_presses.empty()) {
        const char *a = std::getenv("MHF_ABANDON");
        g_abandon_presses = parse_input_script(a != nullptr ? a : "0:start/0.15,2.5:right/0.1,3.5:up/0.1,4.5:up/0.1,5.5:cross/0.15,7:left/0.1,8:cross/0.15");
    }
    const int quest = round < quests.size() ? quests[round] : 0;
    static const int god = std::getenv("MHF_GODMODE") ? std::atoi(std::getenv("MHF_GODMODE")) : 0;
    static const double fight_for = std::getenv("MHF_FIGHT") ? std::atof(std::getenv("MHF_FIGHT")) : 0.0;
    static const int hop_count = std::getenv("MHF_ZONE_HOP") ? std::atoi(std::getenv("MHF_ZONE_HOP")) : 0;
    static const double kill_after = std::getenv("MHF_KILL") ? std::atof(std::getenv("MHF_KILL")) : 0.0;
    static const double stay = std::getenv("MHF_ZONE_STAY") ? std::atof(std::getenv("MHF_ZONE_STAY")) : 3.0;
    static const int end_zone = std::getenv("MHF_ZONE_END") ? std::atoi(std::getenv("MHF_ZONE_END")) : -1;
    static const double log_every = std::getenv("MHF_AUTOLOG") ? std::atof(std::getenv("MHF_AUTOLOG")) : 10.0;
    static const double fight_show = std::getenv("MHF_FIGHT_SHOW") ? std::atof(std::getenv("MHF_FIGHT_SHOW")) : 0.5;
    static const int fight_log_level = std::getenv("MHF_FIGHT_LOG") ? std::atoi(std::getenv("MHF_FIGHT_LOG")) : 0;
    // MHF_FAIR=1: the fight as a player has it, without the autopilot's shortcuts (see above).
    static const bool fair = std::getenv("MHF_FAIR") != nullptr && std::atoi(std::getenv("MHF_FAIR")) != 0;
    static const double walk_for = std::getenv("MHF_ZONE_WALK") ? std::atof(std::getenv("MHF_ZONE_WALK")) : 0.0;
    static const fight::FightBotSettings fighter_settings = [] {
        fight::FightBotSettings settings;
        settings.show_condition = fair ? -1.0 : fight_show; // fair: shaken off, never ended in memory
        settings.far = fair || walk_for > 0.0 ? 800.0f : -1.0f;               // fair: the weapon away for a longer way
        settings.walk_around = fair || walk_for > 0.0;                        // fair: no puts, walking around what stops the hunter
        return settings;
    }();
    static thread_local FightDriver &fighter = *new FightDriver(fighter_settings);
    if ((quest <= 0 && god <= 0 && fight_for <= 0 && hop_count <= 0) || &rt != g_auto_rt || !auto_quest_player()) return;
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value() && region::mh_game_sys.has_value()) {
        auto &m = rt.memory();
        const double now = static_cast<double>(rt.now_us()) / 1e6;
        // Which task overlay runs (an address in its code: the image starts with a header).
        const mhf::psp::Program *task = rt.active_overlay_at(*region::mh_wiki_lobby_overlay_address + 0x1000);
        const std::string_view task_name = task != nullptr ? std::string_view(task->name) : std::string_view();
        // MHF_BARE=1: the test hunter goes to the quest without armour (only the weapon, and that without decorations), so
        // without the skills against roars, wind and tremors.
        static const bool bare = std::getenv("MHF_BARE") != nullptr;
        if (const std::uint32_t game = m.load32(*region::mh_game_sys); bare && !task_name.empty() && task_name != "mhfu_ovl_game_task" && game != 0 &&
                                                                       m.contains(game + kGameSysEquipment, kEquipmentEntries * kEquipmentEntrySize)) {
            bool told = true; // nothing to take off
            for (std::uint32_t i = 1; i < kEquipmentEntries; ++i) told = told && m.load16(game + kGameSysEquipment + i * kEquipmentEntrySize + 2) == 0;
            for (std::uint32_t i = 0; i < kEquipmentEntries; ++i) {
                const std::uint32_t entry = game + kGameSysEquipment + i * kEquipmentEntrySize;
                if (!told) std::fprintf(stderr, "[auto] bare: entry %u kind %u piece %u id %u %08X %08X\n", i, m.load8(entry), m.load8(entry + 1), m.load16(entry + 2), m.load32(entry + 4), m.load32(entry + 8));
                for (std::uint32_t b = i == 0 ? 6 : 2; b < kEquipmentEntrySize; ++b) m.store8(entry + b, 0);
            }
        }
        static thread_local bool driving = false; // the stick and buttons are this function's
        const auto release = [&] {
            if (driving) g_auto_lx = g_auto_ly = 0, g_auto_buttons = 0;
            driving = false;
        };

        if (quest > 0 && task_name.ends_with("_ovl_lobby_task")) {
            const std::uint32_t sys = m.load32(*region::mh_game_sys);
            if (m.contains(sys + kGameSysQuestChoice, 2)) {
                const std::uint16_t chosen = m.load16(sys + kGameSysQuestChoice);
                if (chosen > 1 && chosen != quest) {
                    m.store16(sys + kGameSysQuestChoice, static_cast<std::uint16_t>(quest));
                    std::fprintf(stderr, "[auto] %.1f s the board chose quest %u, now %d\n", now, chosen, quest);
                }
            }
        }
        static thread_local bool in_quest = false, quest_over = false;
        static thread_local double over_since = 0; // when the last large monster died (a next one may still come: an arena's)
        if (!task_name.ends_with("_ovl_game_task")) {
            if (in_quest && task_name.ends_with("_ovl_lobby_task")) {
                in_quest = quest_over = false;
                std::fprintf(stderr, "[auto] %.1f s back in the village\n", now);
                if (chain) {
                    ++round;
                    g_abandon_at = -1;
                    if (round >= quests.size()) {
                        std::fprintf(stderr, "[chain] %.1f s all %zu quests done\n", now, quests.size());
                        rt.exit_program_from_host(0);
                        return release();
                    }
                    // The village's part of the script again, once the hunter stands in the village.
                    g_teleports_done = 0;
                    g_goto_done_at = now + settle;
                    std::fprintf(stderr, "[chain] %.1f s quest %zu of %zu next: %d\n", now, round + 1, quests.size(), quests[round]);
                }
            }
            return release();
        }
        in_quest = true;
        const std::uint32_t p = local_player(m);
        if (p == 0) return release();
        const auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(m.load32(a)); };
        const auto s16 = [&](std::uint32_t a) { return static_cast<int>(static_cast<std::int16_t>(m.load16(a))); };
        const float hx = f32(p + kObjectPosition), hz = f32(p + kObjectPosition + 8);
        if (hx == 0.0f && hz == 0.0f) return release(); // not placed yet (loading)
        const std::uint16_t zone = m.load16(p + kObjectArea);

        static thread_local int hits = 0, lowest = 1000, hops = 0, attacks = 0;
        static thread_local int forced_deaths = 0; // monsters that died only because no last hit came (MHF_KILL's 15 s)
        static thread_local int puts = 0;          // times the hunter was put next to the monster in a fight
        static thread_local double reached_at = -1; // game time the hunter first came into the swings' distance of a monster
        static thread_local long quest_frames = 0;
        static thread_local std::size_t frames_round = 0;
        // Each quest of a chain from its start: the counts and the state below begin anew (`fresh` once per quest).
        const auto fresh = [&](std::size_t &seen) { return seen != round ? (seen = round, true) : false; };
        if (fresh(frames_round)) {
            quest_frames = 0, hits = 0, lowest = 1000, hops = 0, attacks = 0, forced_deaths = 0, puts = 0, reached_at = -1;
            quest_over = false, over_since = 0;
            fighter = FightDriver(fighter_settings); // its times are game times, which begin anew
        }
        const double game_seconds = static_cast<double>(++quest_frames) / 30.0; // game time: logic frames
        // A chain's quest is fought MHF_FIGHT seconds from the hunter's first reaching a monster (one that comes late
        // or far away still gets them), and abandoned 60 s later at the latest.
        if (chain && ((reached_at >= 0 && game_seconds >= reached_at + fight_for) || game_seconds >= fight_for + 60.0)) {
            // The menu opens only for a hunter on its own feet (fight_bot.hpp: group 0, standing or walking): the
            // presses begin then, and again MHF_ABANDON_EVERY seconds (default 18) later if the village has not come.
            static const double every = std::getenv("MHF_ABANDON_EVERY") ? std::atof(std::getenv("MHF_ABANDON_EVERY")) : 18.0;
            const std::uint8_t group = m.load8(p + 0x298), step = m.load8(p + 0x299);
            const bool on_feet = group == 0 && (step == 0 || step == 1 || step == 3);
            if (on_feet && (g_abandon_at < 0 || now >= g_abandon_at + every)) {
                g_abandon_at = now;
                std::fprintf(stderr, "[chain] %.1f s quest %d fought, abandoning\n", now, quest);
            }
            return release();
        }
        if (god > 0) {
            if (god >= 2) {
                if (s16(p + kObjectHealthMost) < kHunterMostHealth) m.store16(p + kObjectHealthMost, kHunterMostHealth);
                if (s16(p + kPlayerStaminaMost) < kHunterMostStamina) m.store16(p + kPlayerStaminaMost, kHunterMostStamina);
            }
            const int health = s16(p + kObjectHealth), most = s16(p + kObjectHealthMost);
            if (health < most) {
                ++hits;
                lowest = std::min(lowest, health);
                if (health <= 0) std::fprintf(stderr, "[auto] %.1f s a hit took the hunter to %d, filled up again\n", now, health);
            }
            if (god >= 3) m.store16(p + kPlayerInvincible, 0);
            if (most > 0) {
                m.store16(p + kObjectHealth, static_cast<std::uint16_t>(most));
                m.store16(p + kObjectHealthRed, static_cast<std::uint16_t>(most));
            }
            m.store16(p + kPlayerStamina, m.load16(p + kPlayerStaminaMost));
        }

        // The first large monster that lives. Once none lives and one has died, the quest is over: hands off, so that
        // the game ends it its own way (the hunter's zone changes kept it from returning to the village).
        std::uint32_t monster = 0;
        const std::uint32_t table = *region::mh_wiki_lobby_overlay_address + kTaskLargeMonsters;
        for (std::uint32_t i = 0; i < 3 && monster == 0; ++i) {
            const std::uint32_t e = m.load32(table + i * 4);
            if (e != 0 && m.contains(e, kObjectHealthMost + 2) && s16(e + kObjectHealthMost) >= kLargeHealth &&
                s16(e + kObjectHealth) > 0)
                monster = e;
        }
        // The damage done to the large monsters: the health each lost since the last frame (the autopilot's own
        // writes are not counted, set_health takes them as seen). Added up while fighting, before MHF_KILL, in game
        // time (logic frames), so that a slow machine measures the same as the console.
        static thread_local std::map<std::uint32_t, int> &seen_health = *new std::map<std::uint32_t, int>;
        if (static thread_local std::size_t r = 0; fresh(r)) seen_health.clear();
        int lost = 0;
        for (std::uint32_t i = 0; i < 3; ++i) {
            const std::uint32_t e = m.load32(table + i * 4);
            if (e == 0 || !m.contains(e, kObjectHealthMost + 2) || s16(e + kObjectHealthMost) < kLargeHealth) continue;
            const int health = s16(e + kObjectHealth);
            if (const auto it = seen_health.find(e); it != seen_health.end() && health < it->second) lost += it->second - health;
            seen_health[e] = health;
        }
        const auto set_health = [&](std::uint32_t e, int health) {
            m.store16(e + kObjectHealth, static_cast<std::uint16_t>(health));
            seen_health[e] = health;
        };
        static thread_local double fight_seconds = 0;
        static thread_local long damage = 0, damage_all = 0;
        damage_all += lost;
        static thread_local int damage_hits = 0;
        if (static thread_local std::size_t r = 0; fresh(r)) fight_seconds = 0, damage = damage_all = lost, damage_hits = 0;
        const float mx = monster ? f32(monster + kObjectPosition) : 0.0f, mz = monster ? f32(monster + kObjectPosition + 8) : 0.0f;
        const std::uint16_t monster_zone = monster ? m.load16(monster + kObjectArea) : 0;
        const double dist = monster ? std::hypot(mx - hx, mz - hz) : 0.0;

        // Zones: the exits of each zone seen (read once the zone has settled), and how often each was visited.
        static thread_local std::map<std::uint16_t, std::vector<StageExit>> &exits = *new std::map<std::uint16_t, std::vector<StageExit>>;
        static thread_local std::map<std::uint16_t, int> &visits = *new std::map<std::uint16_t, int>;
        static thread_local std::uint16_t last_zone = 0xFFFF, came_from = 0xFFFF;
        static thread_local double zone_since = 0, put_at = -100;
        static thread_local int put_to = -1; // the zone of the exit the hunter was put on, -1 none
        static thread_local bool fighting = fight_for > 0;
        static thread_local double fight_left = fight_for;
        static thread_local int hops_left = hop_count;
        if (static thread_local std::size_t r = 0; fresh(r)) {
            exits.clear(), visits.clear(), last_zone = came_from = 0xFFFF, zone_since = 0, put_at = -100, put_to = -1;
            fighting = fight_for > 0, fight_left = fight_for, hops_left = hop_count;
        }
        // The fight's and the zone hops' times count in game time (a logic frame each), as the console plays them; a
        // slow machine (lavapipe) takes longer for the same fight.
        const double dt = 1.0 / 30.0;
        if (zone != last_zone) {
            if (last_zone != 0xFFFF) {
                ++hops;
                std::fprintf(stderr, "[hop] %.1f s zone %u -> %u after %.1f s%s\n", now, last_zone, zone, now - zone_since,
                             put_to == zone ? "" : " (not the exit it was put on)");
                if (!fighting && hops_left > 0 && --hops_left == 0 && fight_for > 0) {
                    fighting = true;
                    fight_left = fight_for;
                }
            }
            came_from = last_zone;
            last_zone = zone;
            zone_since = now;
            put_to = -1;
            ++visits[zone];
        }
        static thread_local double read_at = 0; // the zone's overlay may come a moment after the hunter: read until it has exits
        if (!exits.contains(zone) && now - zone_since >= 1.0 && now >= read_at) {
            read_at = now + 1.0;
            if (std::vector<StageExit> found = stage_exits(m, zone); !found.empty()) {
                std::string to;
                for (const StageExit &e : found) to += " " + std::to_string(e.to);
                std::fprintf(stderr, "[hop] zone %u exits:%s\n", zone, to.c_str());
                exits[zone] = std::move(found);
            } else if (now - zone_since >= 20.0 && now - zone_since < 21.0) {
                std::fprintf(stderr, "[hop] zone %u: no exits found\n", zone);
            }
        }
        // A map of one zone (an arena) has no exits to change zones by: fight instead of waiting for a change.
        if (!fighting && fight_for > 0 && !exits.contains(zone) && now - zone_since >= 6.0) {
            std::fprintf(stderr, "[hop] %.1f s zone %u has no exits: fighting\n", now, zone);
            fighting = true;
            fight_left = fight_for;
            hops_left = 0;
        }

        constexpr double kTau = 6.283185307179586;
        const std::uint32_t yaw = m.load32(p + kObjectYaw) & 0xFFFF;
        const auto put = [&](float x, float y, float z, std::uint32_t face) {
            m.store32(p + kObjectPosition, std::bit_cast<std::uint32_t>(x));
            m.store32(p + kObjectPosition + 4, std::bit_cast<std::uint32_t>(y));
            m.store32(p + kObjectPosition + 8, std::bit_cast<std::uint32_t>(z));
            m.store32(p + kObjectYaw, face);
        };
        // Ground, per zone: where the hunter stood a while after walking there (not just put down) and where a large
        // monster walked (its lowest heights in the zone, not in flight). The hunter is only ever put on such a place:
        // a point picked around the monster may be behind a wall, outside the map or in the air.
        static thread_local std::map<std::uint16_t, std::vector<std::array<float, 3>>> &ground = *new std::map<std::uint16_t, std::vector<std::array<float, 3>>>;
        static thread_local std::map<std::uint16_t, float> &monster_low = *new std::map<std::uint16_t, float>;
        if (static thread_local std::size_t r = 0; fresh(r)) ground.clear(), monster_low.clear();
        const auto remember = [&](std::uint16_t z, float x, float y, float w) {
            auto &v = ground[z];
            for (const auto &g : v)
                if (std::hypot(g[0] - x, g[2] - w) < 120.0f) return;
            if (v.size() >= 400) v.erase(v.begin());
            v.push_back({x, y, w});
        };
        {
            static thread_local float last_hy = 0;
            static thread_local double steady_since = 0;
            const float hy = f32(p + kObjectPosition + 4);
            if (std::abs(hy - last_hy) > 2.0f) steady_since = now;
            last_hy = hy;
            // not where the hunter hangs below the map (far under where the monster walks)
            const auto seen = monster_low.find(zone);
            if (now - put_at > 4.0 && now - steady_since > 0.5 && (seen == monster_low.end() || hy > seen->second - 200.0f))
                remember(zone, hx, hy, hz);
            if (monster != 0) {
                const float my = f32(monster + kObjectPosition + 4);
                float &low = monster_low.try_emplace(monster_zone, my).first->second;
                low = std::min(low, my);
                if (my <= low + 150.0f) remember(monster_zone, mx, my, mz);
            }
        }
        // Ground in or next to one of zone `z`'s exits (when they are known): arriving there loads the zone the exit
        // leads to at once. Found 2026-12-17 with four hunters and a Tigrex standing by the exit of zone 108: they went
        // 108 -> 107 -> 108 again and again, 0.9 s after each arrival.
        const auto in_exit = [&](std::uint16_t z, float x, float w) {
            const auto known = exits.find(z);
            if (known == exits.end()) return false;
            for (const StageExit &e : known->second)
                if (std::hypot(e.x - x, e.z - w) < e.radius + 150.0f) return true;
            return false;
        };
        // The known ground in zone `z` nearest to 300 units from (x, w), at least 120 away; `skip` passes over the
        // best ones (another try when the hunter got stuck at the first).
        const auto ground_near = [&](std::uint16_t z, float x, float w, int skip, std::array<float, 3> &out) {
            const auto it = ground.find(z);
            if (it == ground.end()) return false;
            std::vector<std::pair<float, std::array<float, 3>>> c;
            for (const auto &g : it->second) {
                const float d = std::hypot(g[0] - x, g[2] - w);
                if (d >= 120.0f && !in_exit(z, g[0], g[2])) c.push_back({std::abs(d - 300.0f), g});
            }
            if (c.empty()) return false;
            std::sort(c.begin(), c.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
            out = c[static_cast<std::size_t>(skip) % c.size()].second;
            return true;
        };
        const auto facing = [&](float fx, float fz, float tx, float tz) {
            return static_cast<std::uint32_t>(std::lround(std::atan2(tx - fx, tz - fz) / kTau * 65536.0)) & 0xFFFF;
        };
        driving = true;
        g_auto_lx = g_auto_ly = 0;
        g_auto_buttons = 0;

        // MHF_KILL=<seconds>: after fighting one monster that long its health becomes 1, so that the next hit kills it
        // the game's own way (dying, the body, carving); the hunter carves (Circle) and goes on to the next one.
        static thread_local std::uint32_t target = 0, carve = 0;
        static thread_local double target_for = 0, carve_until = 0;
        static thread_local bool target_low = false;
        if (static thread_local std::size_t r = 0; fresh(r)) target = carve = 0, target_for = carve_until = 0, target_low = false;
        if (target != 0 && target != monster) {
            const bool dead = m.contains(target, kObjectHealthMost + 2) && s16(target + kObjectHealth) <= 0;
            std::fprintf(stderr, "[auto] %.1f s monster %u %s\n", now, m.load8(target + kMonsterKind), dead ? "died" : "is gone");
            if (dead) ++g_auto_killed;
            if (dead && m.load16(target + kObjectArea) == zone) carve = target, carve_until = now + 12.0;
            if (dead && monster == 0) {
                quest_over = true;
                over_since = now;
                std::fprintf(stderr, "[auto] %.1f s no large monster lives: the quest is over, hands off after carving\n", now);
            }
            target = 0;
        }
        // MHF_END_AFTER_QUEST=1: once no large monster lives and the carving is done, one result line and the game
        // ends (a forced quest does not end on its own; the run need not wait for its time limit).
        static const bool end_after = std::getenv("MHF_END_AFTER_QUEST") != nullptr;
        static thread_local bool ended = false;
        if (quest_over && monster != 0) {
            quest_over = false; // the next one came (a quest whose monsters come one after another)
            std::fprintf(stderr, "[auto] %.1f s another large monster came\n", now);
        }
        if (end_after && quest_over && !ended && now > carve_until + 1.0 && now > over_since + 25.0) {
            ended = true;
            std::fprintf(stderr, "[autotest] result quest %d done at %.1f s: %d large monster(s) killed, %d hits taken (lowest health %d), "
                         "%d attacks, %d zone changes, %zu overlays; damage %ld in %.0f s of fighting (%.0f a minute), %d hits landed; "
                         "combos %d landed %d missed, %d conditions ended, %d monster(s) died without a last hit; %s: monster reached "
                         "after %.0f s, %d puts, stuck %d times\n",
                         quest, now, g_auto_killed, hits, lowest, attacks, hops, g_auto_overlays.size(), damage, fight_seconds,
                         fight_seconds > 0 ? static_cast<double>(damage) * 60.0 / fight_seconds : 0.0, damage_hits,
                         fighter.combos_landed(), fighter.combos_missed(), fighter.bot().conditions_ended(), forced_deaths,
                         fair ? "fair" : "with shortcuts", reached_at, puts, fighter.bot().stuck_count());
            rt.exit_program_from_host(0);
            return release();
        }
        const bool engaged = fighting && monster != 0 && monster_zone == zone;
        if (engaged && monster != target) target = monster, target_for = 0, target_low = false;
        // Carve only once no large monster lives: with another one left the hunter turns to it at once (Circle with
        // the weapon out would only strike the body).
        if (carve != 0 && monster != 0) carve = 0;
        // What the bot sees of player 1 this frame (the monster may be 0: walking only).
        const auto fight_frame = [&](std::uint32_t bones, std::uint32_t bone_count) {
            return mhf::mhfu::FightFrame{p, monster, g_fight_camera, hunter_view_camera(rt, p), game_seconds, damage_all, bones, bone_count};
        };
        const auto hold = [&](const fight::FightPad &pad) {
            g_auto_lx = pad.stick_x;
            g_auto_ly = pad.stick_y;
            g_auto_buttons = pad.buttons;
        };
        if (carve != 0 && now < carve_until && m.load16(carve + kObjectArea) == zone) {
            // Walk to the body, then the weapon away (Square) and carve (Circle): carving reaches only close by.
            const float cx = f32(carve + kObjectPosition), cz = f32(carve + kObjectPosition + 8);
            const bool out = (m.load8(p + 0x410) & 8) != 0;
            if (std::hypot(cx - hx, cz - hz) > 90.0f) {
                hold(fighter.travel(m, fight_frame(0, 0), cx, cz));
            } else if (std::fmod(game_seconds, 0.8) < 0.1) {
                g_auto_buttons = out ? mhf::psp::buttons::kSquare : mhf::psp::buttons::kCircle;
            }
        } else if (quest_over) {
            g_auto_lx = g_auto_ly = 0; // carved: leave the rest to the game
        } else if (engaged) {
            // Put the hunter next to the monster when it is far: close, where the monster stands (the ground there is
            // the monster's), a little above it. Again from another side when the hunter has not moved for a while
            // (in a wall, or on a ledge's edge).
            static thread_local double teleported_at = -100, still_since = game_seconds, near_since = game_seconds;
            static thread_local float last_x = 0, last_z = 0;
            static thread_local int side = 0;
            if (static thread_local std::size_t r = 0; fresh(r)) teleported_at = -100, still_since = near_since = game_seconds, side = 0;
            if (std::hypot(hx - last_x, hz - last_z) > 5.0f) still_since = game_seconds, last_x = hx, last_z = hz;
            // stuck: not moving while still far from the monster (swinging in place next to it is fighting)
            const bool stuck = dist > 600.0 && game_seconds - still_since > 6.0 && game_seconds - teleported_at > 6.0;
            // (not more than once a second: with no known ground near the monster the hunter stays where it is)
            // A giant monster (its bones known): the hunter walks to a leg, far from the monster's middle.
            std::uint32_t bones = 0, bone_count = 0;
            if (monster == m.load32(table)) mhf::mhfu::giant_bones(m, table, monster, bones, bone_count);
            // The bot walks: a put only for a long way that lasts (a quick monster, Kirin, keeps jumping 1500 away and
            // back; a throw sends the hunter far too), or when stuck. MHF_FAIR: never.
            // MHF_ARENA: kept in sight of the monster.
            static const bool arena = std::getenv("MHF_ARENA") != nullptr;
            const double far = bone_count > 0 ? 3500.0 : arena ? 1200.0 : 2500.0;
            if (dist <= far) near_since = game_seconds;
            const bool far_away = game_seconds - near_since > 3.0 && game_seconds - teleported_at > 3.0;
            if (!fair && (far_away || stuck)) {
                if (stuck) ++side;
                std::array<float, 3> g{};
                if (ground_near(zone, mx, mz, side, g)) {
                    put(g[0], g[1] + 30.0f, g[2], facing(g[0], g[2], mx, mz));
                    std::fprintf(stderr, "[auto] %.1f s put %.0f from the monster on known ground\n", now, std::hypot(g[0] - mx, g[2] - mz));
                    ++puts;
                }
                // else no ground known near it yet: walk there (a guessed point may be in a wall or off the map)
                teleported_at = still_since = game_seconds;
                put_at = now;
            }
            // The fight itself: the bot holds the stick and the buttons as a player would (fight_bot.hpp).
            const fight::FightPad pad = fighter.frame(m, fight_frame(bones, bone_count));
            hold(pad);
            if (reached_at < 0 && dist <= fighter.bot().swing_distance() + 100.0f) {
                reached_at = game_seconds;
                std::fprintf(stderr, "[auto] %.1f s the hunter reached the monster %.1f s into the quest\n", now, game_seconds);
            }
            attacks = fighter.bot().combos();
            static fight::FightBot::State logged_state = fight::FightBot::State::approach;
            static fight::Condition logged_condition = fight::Condition::free;
            static thread_local std::uint32_t logged_action = 0, logged_buttons = 0;
            const std::uint32_t action = static_cast<std::uint32_t>(m.load8(p + 0x298)) << 8 | m.load8(p + 0x299);
            const bool detail = fight_log_level >= 2 && (action != logged_action || pad.buttons != logged_buttons);
            logged_action = action;
            logged_buttons = pad.buttons;
            if (fight_log_level > 0 && (detail || fighter.bot().state() != logged_state || fighter.condition() != logged_condition)) {
                logged_state = fighter.bot().state();
                logged_condition = fighter.condition();
                const std::string state(fight::FightBot::state_name(logged_state));
                const std::string condition(fight::condition_name(logged_condition));
                const std::string weapon(fight::weapon_name(fighter.weapon()));
                const int off = fight::angle_difference(static_cast<fight::Angle>(yaw), fight::angle_towards(hx, hz, mx, mz));
                std::fprintf(stderr, "[fight] %.2f (%.1f s) %s, hunter %s (action %u/%u), %s out %d, distance %.0f (swings from "
                             "%.0f), facing off by %d, bone %d of %u, pad %d %d %X, view off %d, combos %d landed %d missed %d\n",
                             game_seconds, now, state.c_str(), condition.c_str(), m.load8(p + 0x298), m.load8(p + 0x299), weapon.c_str(),
                             (m.load8(p + 0x410) & 8) != 0 ? 1 : 0, dist, fighter.bot().swing_distance(), off,
                             fighter.aimed_bone(), bone_count, pad.stick_x, pad.stick_y, pad.buttons, fighter.bot().orientation_off(), fighter.bot().combos(), fighter.combos_landed(), fighter.combos_missed());
            }
            if (pad.end_condition)
                std::fprintf(stderr, "[fight] %.2f the hunter was %s for %.1f s: back on the feet\n", game_seconds,
                             std::string(fight::condition_name(fighter.condition())).c_str(), fight_show);
            if (!target_low) {
                fight_seconds += 1.0 / 30.0; // a logic frame
                damage += lost;
                if (lost > 0) ++damage_hits;
            }
            const int mh = s16(monster + kObjectHealth), mm = s16(monster + kObjectHealthMost);
            target_for += dt;
            if (!fair && kill_after > 0 && target_for >= kill_after && !target_low) {
                target_low = true;
                set_health(monster, 1);
                std::fprintf(stderr, "[auto] %.1f s monster %u health %d -> 1\n", now, m.load8(monster + kMonsterKind), mh);
            }
            if (!fair && !target_low && mh < mm / 4) set_health(monster, mm / 2);
            fight_left -= dt;
            if (!fair && target_low && target_for >= kill_after + 15.0 && mh > 0) {
                set_health(monster, 0); // no last hit came (a flying monster, wind): let it die anyway
                std::fprintf(stderr, "[auto] %.1f s monster %u got no last hit in 15 s, health -> 0\n", now, m.load8(monster + kMonsterKind));
                ++forced_deaths;
            }
            if (target_low) {
                // the last hit first: no zone changes in between
            } else if (fight_left <= 0 && hop_count > 0) {
                fighting = false;
                hops_left = hop_count;
            } else if (fight_left <= 0) {
                fight_left = fight_for;
            }
        } else if (zone != end_zone && ((fighting && monster != 0) || hops_left > 0 || (hop_count > 0 && fight_for <= 0))) {
            // Leave the zone: towards the monster when fighting (the first step of a way through the zones seen),
            // else to the neighbour seen least, not back where the hunter came from if there is another.
            const auto it = exits.find(zone);
            // Walked through the first time; a zone seen already is only passed (the way to the exit wanted may lead into another).
            const double walk_here = walk_for > 0.0 ? (visits[zone] > 1 ? 1.5 : walk_for) : 0.0;
            const bool walking = !fighting && walk_here > 1.5 && now - zone_since < walk_here;
            const bool due = now - zone_since >= (fighting ? 1.5 : walk_for > 0.0 ? walk_here : stay) && now - put_at >= 3.0;
            static thread_local double at_log = 0;
            if (walk_for > 0.0 && now >= at_log) {
                at_log = now + 0.5;
                std::fprintf(stderr, "[at] zone %u %.0f %.0f %.0f\n", zone, hx, f32(p + kObjectPosition + 4), hz);
            }
            // Fighting and the monster is in another zone: straight there in one load. One exit of this zone is
            // rewritten in memory to lead to the monster's zone, its arrival a little in front of the monster, facing
            // it; the hunter is put on it. The rewritten record goes with this zone's overlay (loaded afresh when the
            // hunter comes back), so the map is not changed for long.
            std::array<float, 3> g{};
            bool landing = false;
            if (!fair && due && fighting && monster != 0 && monster_zone != zone && it != exits.end() && !it->second.empty()) {
                landing = ground_near(monster_zone, mx, mz, 0, g);
                const float my = f32(monster + kObjectPosition + 4);
                if (!landing && my <= monster_low[monster_zone] + 150.0f) {
                    // Only the monster's own spot is known there (the quest has just begun): 250 in front of it, at
                    // its height (it stands on the ground).
                    const double look = static_cast<double>(m.load32(monster + kObjectYaw) & 0xFFFF) / 65536.0 * kTau;
                    g = {mx + static_cast<float>(std::sin(look)) * 250.0f, my, mz + static_cast<float>(std::cos(look)) * 250.0f};
                    landing = !in_exit(monster_zone, g[0], g[2]);
                }
            }
            if (landing) {
                // Arrive on ground the monster walked in its zone, facing it. Without any known there, the way
                // through the zones below is taken instead.
                const StageExit &e = it->second.front();
                m.store32(e.at + 36, std::bit_cast<std::uint32_t>(g[0]));
                m.store32(e.at + 40, std::bit_cast<std::uint32_t>(g[1] + 30.0f));
                m.store32(e.at + 44, std::bit_cast<std::uint32_t>(g[2]));
                m.store32(e.at + 48, facing(g[0], g[2], mx, mz));
                m.store32(e.at, monster_zone);
                put(e.x, e.y + 50.0f, e.z, yaw);
                put_to = monster_zone;
                put_at = now;
                std::fprintf(stderr, "[hop] %.1f s to the monster: zone %u -> %u, arriving in front of it\n", now, zone, monster_zone);
            } else if ((due || fair || walking) && it != exits.end() && !it->second.empty()) {
                int next_zone = -1;
                if (fighting) {
                    std::map<std::uint16_t, std::uint16_t> first; // zone -> the first step towards it
                    std::vector<std::uint16_t> todo{zone};
                    first[zone] = zone;
                    for (std::size_t i = 0; i < todo.size() && !first.contains(monster_zone); ++i) {
                        const auto known = exits.find(todo[i]);
                        if (known == exits.end()) continue;
                        for (const StageExit &e : known->second) {
                            if (first.contains(e.to)) continue;
                            first[e.to] = todo[i] == zone ? e.to : first[todo[i]];
                            todo.push_back(e.to);
                        }
                    }
                    if (first.contains(monster_zone)) next_zone = first[monster_zone];
                }
                if (!fighting && walk_for > 0.0) { // the way to the nearest zone not seen yet; none left: the tour is over
                    std::map<std::uint16_t, std::uint16_t> first{{zone, zone}};
                    std::vector<std::uint16_t> todo{zone};
                    for (std::size_t i = 0; i < todo.size() && next_zone < 0; ++i) {
                        const auto known = exits.find(todo[i]);
                        if (known == exits.end()) continue;
                        for (const StageExit &e : known->second) {
                            if (!first.try_emplace(e.to, todo[i] == zone ? e.to : first[todo[i]]).second) continue;
                            todo.push_back(e.to);
                            if (visits[e.to] == 0) {
                                next_zone = first[e.to];
                                break;
                            }
                        }
                    }
                    if (next_zone < 0 && now - zone_since >= walk_here) {
                        std::fprintf(stderr, "[hop] %.1f s every zone seen (%zu)\n", now, exits.size());
                        rt.exit_program_from_host(0);
                        return release();
                    }
                }
                const StageExit *pick = nullptr;
                for (const StageExit &e : it->second) {
                    if (next_zone >= 0) {
                        if (e.to == next_zone) pick = &e;
                        continue;
                    }
                    const auto score = [&](const StageExit &x) { return visits[x.to] * 2 + (x.to == came_from ? 1 : 0); };
                    if (pick == nullptr || score(e) < score(*pick)) pick = &e;
                }
                if (pick != nullptr && (fair || walking)) {
                    // MHF_FAIR, MHF_ZONE_WALK: walk there (into the exit, as a player leaves the zone), around what is in the way
                    hold(fighter.travel(m, fight_frame(0, 0), pick->x, pick->z));
                    put_to = pick->to;
                } else if (pick != nullptr) {
                    put(pick->x, pick->y + 50.0f, pick->z, yaw);
                    put_to = pick->to;
                    put_at = now;
                }
            }
        }

        static thread_local double log_at = 0;
        if (log_every > 0 && now >= log_at) {
            log_at = now + log_every;
            std::fprintf(stderr, "[auto] %.0f s zone %u health %d/%d stamina %d/%d hits %d (lowest %d) zones %d attacks %d %s",
                         now, zone, s16(p + kObjectHealth), s16(p + kObjectHealthMost), s16(p + kPlayerStamina),
                         s16(p + kPlayerStaminaMost), hits, lowest == 1000 ? -1 : lowest, hops, attacks,
                         fighting ? "fighting" : "hopping");
            if (monster != 0)
                std::fprintf(stderr, " | monster %u health %d/%d zone %u distance %.0f\n", m.load8(monster + kMonsterKind),
                             s16(monster + kObjectHealth), s16(monster + kObjectHealthMost), monster_zone, dist);
            else
                std::fprintf(stderr, " | no large monster\n");
        }
    } else {
        (void)rt;
    }
}

// Test autopilot, the boot (player 1 only, off unless set): MHF_BOOT=<n> goes from the title screen into the village
// with the save's n-th character (1 to 3) as fast as the game lets it, without timed presses (the first start after a
// new build compiles shaders and is slower). Presses are short (0.1 s) every 0.3 s:
// - title, logos, game menu (the demo task): Start and Cross in turns, which skips the logos and takes "Continue";
// - character select (no task overlay between the demo and the village): 6.5 s for the list, n - 1 times Down, then
//   Cross (pick, Yes, the memory stick note, loading);
// - village: Cross through any text until the hunter can walk (MHF_GOTO moves them away from where they stood), then
//   nothing more: the scripted input's village part (times from 1000) counts from MHF_GOTO's arrival.
// MHF_BOOT=-1 presses nothing and only logs the tasks as they come (what the game does on its own).
void boot_frame(Runtime &rt) {
    static const int character = std::getenv("MHF_BOOT") ? std::atoi(std::getenv("MHF_BOOT")) : 0;
    static thread_local bool done = false;
    if (character == 0 || done || &rt != g_auto_rt) return;
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value()) {
        namespace buttons = mhf::psp::buttons;
        const mhf::psp::Program *task = rt.active_overlay_at(*region::mh_wiki_lobby_overlay_address + 0x1000);
        const std::string name = task != nullptr ? task->name : std::string();
        const double now = static_cast<double>(rt.now_us()) / 1e6;
        static thread_local std::string &last = *new std::string("?");
        static thread_local double entered = 0;
        static thread_local bool demo_seen = false;
        if (name != last) {
            last = name;
            entered = now;
            std::fprintf(stderr, "[boot] %.1f s task %s\n", now, name.empty() ? "-" : name.c_str());
        }
        if (character < 0) return; // MHF_BOOT=-1: only tells the screens (tasks) as they come, presses nothing
        g_auto_buttons = 0;
        const double t = now - entered;
        const bool press = std::fmod(t, 0.3) < 0.1;
        const int step = static_cast<int>(t / 0.3);
        if (name.ends_with("_ovl_demo_task")) {
            demo_seen = true;
            if (press) g_auto_buttons = step % 2 == 0 ? buttons::kStart : buttons::kCross;
        } else if (name.empty()) {
            // The list shows after "Now loading", about 5 s in; a Down before it is lost and the first character
            // would be loaded. Then Down every 0.6 s, Cross 0.6 s after the last.
            if (!demo_seen || t < 6.5) return;
            const double u = t - 6.5;
            // The list opens on the character played last. Its cursor (0..2) is kept in three places (US, found
            // 2026-12-15 with Down pressed twice: only these went 2, 0, 1 with the screen and stood still between the
            // presses). boot_list.hpp decides, also where it cannot be read (EU).
            static thread_local mhf::mhfu::BootList list;
            static thread_local int logged = -1;
            static thread_local auto mode = mhf::mhfu::BootList::Mode::Cursor;
            const std::uint8_t cursor[3] = {rt.memory().load8(0x09FBE780u), rt.memory().load8(0x09FBE83Cu), rt.memory().load8(0x09A06BD8u)};
            const auto pressed = list.step(u, character - 1, cursor);
            if (list.mode() != mode) {
                mode = list.mode();
                std::fprintf(stderr, "[boot] %.1f s the list's cursor %s (%d %d %d): timed presses\n", now,
                             mode == mhf::mhfu::BootList::Mode::StoodStill ? "does not move" : "not known", cursor[0], cursor[1], cursor[2]);
            } else if (mode == mhf::mhfu::BootList::Mode::Cursor && logged != cursor[0]) {
                logged = cursor[0];
                std::fprintf(stderr, "[boot] %.1f s the list's cursor on %d\n", now, logged + 1);
            }
            if (pressed != mhf::mhfu::BootList::Press::None)
                g_auto_buttons = pressed == mhf::mhfu::BootList::Press::Cross ? buttons::kCross : buttons::kDown;
        } else if (name.ends_with("_ovl_lobby_task")) {
            static thread_local float x0 = 0, z0 = 0;
            const std::uint32_t p = local_player(rt.memory());
            if (p == 0) return;
            const float x = std::bit_cast<float>(rt.memory().load32(p + 0x200)), z = std::bit_cast<float>(rt.memory().load32(p + 0x208));
            if (x == 0.0f && z == 0.0f) return;
            if (x0 == 0.0f && z0 == 0.0f) x0 = x, z0 = z;
            if (std::hypot(x - x0, z - z0) > 50.0f) {
                done = true;
                std::fprintf(stderr, "[boot] %.1f s in the village, the hunter walks\n", now);
                return;
            }
            if (press) g_auto_buttons = buttons::kCross;
        }
    } else {
        (void)rt;
    }
}

// MHF_FAST_QUEST=1 (with MHF_BOOT and MHF_QUEST): from the village into the quest as fast as the game lets it, going by what it
// shows and not by times: to the old lady, Cross until a quest is chosen, then to the village's way out and off.
// MHF_QUEST_PLAYER=<k> (with MHF_AUTO_ALL=1): only player k goes, the others stay in the village.
bool auto_quest_player() {
    static const int only = std::getenv("MHF_QUEST_PLAYER") != nullptr ? std::atoi(std::getenv("MHF_QUEST_PLAYER")) : 0;
    return only == 0 || only == g_live_player;
}
void fast_quest_frame(Runtime &rt) {
    static const int on_value = std::getenv("MHF_FAST_QUEST") != nullptr ? std::atoi(std::getenv("MHF_FAST_QUEST")) : 0;
    static const bool on = on_value != 0;
    if (!on || &rt != g_auto_rt || !auto_quest_player()) return;
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value() && region::mh_game_sys.has_value()) {
        namespace buttons = mhf::psp::buttons;
        auto &m = rt.memory();
        static thread_local int step = 0;
        static thread_local double since = 0;
        const double now = static_cast<double>(rt.now_us()) / 1e6;
        const mhf::psp::Program *task = rt.active_overlay_at(*region::mh_wiki_lobby_overlay_address + 0x1000);
        if (task == nullptr || !std::string_view(task->name).ends_with("_ovl_lobby_task")) {
            if (step == 3) g_auto_buttons = 0;
            step = 0;
            return;
        }
        const std::uint32_t p = local_player(m);
        if (p == 0) return;
        const auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(m.load32(a)); };
        if (f32(p + 0x200) == 0.0f && f32(p + 0x208) == 0.0f) return;
        const auto put = [&](float x, float z, std::uint32_t angle) {
            m.store32(p + 0x200, std::bit_cast<std::uint32_t>(x));
            m.store32(p + 0x204, std::bit_cast<std::uint32_t>(-781.0f));
            m.store32(p + 0x208, std::bit_cast<std::uint32_t>(z));
            m.store32(p + 0x1F4, angle);
        };
        const auto next = [&](int to, const char *what) {
            step = to, since = now;
            std::fprintf(stderr, "[quest] %.1f s %s\n", now, what);
        };
        const double t = now - since;
        const bool press = std::fmod(t, 0.3) >= 0.2;
        const std::uint32_t sys = m.load32(*region::mh_game_sys);
        const bool chosen = m.contains(sys + kGameSysQuestChoice, 2) && m.load16(sys + kGameSysQuestChoice) > 1;
        if (step == 0) {
            next(1, "in the village");
        } else if (step == 1) {
            if (t < 0.3) return;
            put(10394.0f, 8590.0f, 32768);
            next(2, "to the old lady");
        } else if (step == 2) {
            g_auto_buttons = press ? buttons::kCross : 0;
            if (chosen) {
                if (on_value != 2) put(10000.0f, 8250.0f, 0);
                next(3, "a quest is chosen, to the way out");
            } else if (t > 12.0) {
                next(1, "no quest chosen, again");
            }
        } else {
            // The quest is only looked at yet: Cross takes it and closes the text, Square leaves. Not Circle, which takes it back.
            g_auto_buttons = press ? (static_cast<int>(t / 0.3) % 2 == 0 ? buttons::kCross : buttons::kSquare) : 0;
            // MHF_FAST_QUEST=2: stays by the old lady when the texts are closed (what the screen does after a menu).
            // Then walks away from her for 3 s, as a player does.
            if (on_value == 2) {
                if (t > 4.0) g_auto_buttons = 0;
                g_auto_lx = 0, g_auto_ly = t > 5.0 && t < 8.0 ? 120 : 0;
                return;
            }
            if (std::hypot(f32(p + 0x200) - 10000.0f, f32(p + 0x208) - 8250.0f) > 100.0f) put(10000.0f, 8250.0f, 0);
        }
    } else {
        (void)rt;
    }
}

// The game plays the music of its title screen and menus with its sound engine (sceSasCore), with the sound effects,
// and the music of the village, the hall and the quests with sceAtrac3plus (measured with MHF_AUDIO_LOG, 2026-12-14):
// outside them the long stereo recordings the sound engine plays are music (hle_sas.cpp, is_music): the music volume
// applies to them, and in split screen one game's is heard. Whose decides where its player is (shared_music.hpp); while a
// task is loaded, where they were.
void music_frame(Runtime &rt) {
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value()) {
        const mhf::psp::Program *task = rt.active_overlay_at(*region::mh_wiki_lobby_overlay_address + 0x1000);
        const std::string_view name = task != nullptr ? std::string_view(task->name) : std::string_view();
        rt.set_sas_plays_music(!name.ends_with("_ovl_lobby_task") && !name.ends_with("_ovl_game_task"));
        // (arcade_task is the Training School's menu; its quests are game_task's.)
        if (name.ends_with("_ovl_lobby_task") || name.ends_with("_ovl_arcade_task")) rt.set_music_place(Runtime::MusicPlace::village);
        else if (name.ends_with("_ovl_game_task")) rt.set_music_place(Runtime::MusicPlace::quest);
        else if (!name.empty()) rt.set_music_place(Runtime::MusicPlace::menus);
    } else {
        (void)rt;
    }
}

// MHF_LIVE=<folder>: a running game steered from outside, to find a way through menus once before it is written down here.
// Player k's game takes <folder>/p<k> when it comes (written under another name, then renamed) and removes it: one command a
// line, "press <script>" (as --input, times from now), "put x y z angle", "shot" (the picture, to <folder>/p<k>.png). After each
// file it says where the hunter is. "exits" lists the zone's exits, "wide <aspect>" sets the widest picture, "display <name>" how much of the display is drawn (as --screen-display), "walk <x> <y> <seconds>" holds the stick (-127..127). With MHF_AUTO_ALL=1
// for every player.
std::atomic<float> g_live_widest{-1.0f};
std::atomic<int> g_live_display{-1};
void live_frame(Runtime &rt) {
    static const char *folder = std::getenv("MHF_LIVE");
    if (folder == nullptr || &rt != g_auto_rt) return;
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value() && region::mh_game_sys.has_value()) {
        static thread_local std::vector<ScriptedPress> &presses = *new std::vector<ScriptedPress>;
        static thread_local double from = 0;
        static thread_local unsigned frames = 0;
        static thread_local bool held = false;
        const double now = static_cast<double>(rt.now_us()) / 1e6;
        std::uint32_t down = 0;
        for (const ScriptedPress &p : presses) {
            if (now >= from + p.at_seconds && now < from + p.at_seconds + p.duration) down |= p.buttons;
        }
        if (held || down != 0) g_auto_buttons = down;
        held = down != 0;
        static thread_local double walk_until = 0;
        static thread_local int walk_x = 0, walk_y = 0;
        if (walk_until != 0) {
            const bool on = now < walk_until;
            g_auto_lx = on ? walk_x : 0, g_auto_ly = on ? walk_y : 0;
            if (!on) walk_until = 0;
        }
        if (++frames % 4u != 0) return;
        const std::filesystem::path base = std::filesystem::path(folder) / ("p" + std::to_string(g_live_player));
        std::FILE *file = std::fopen(base.string().c_str(), "rb");
        if (file == nullptr) return;
        char text[1024];
        const std::size_t size = std::fread(text, 1, sizeof text - 1, file);
        std::fclose(file);
        text[size] = '\0';
        std::error_code ec;
        std::filesystem::remove(base, ec);
        auto &m = rt.memory();
        const std::uint32_t p = local_player(m), sys = m.load32(*region::mh_game_sys);
        for (char *line = std::strtok(text, "\n"); line != nullptr; line = std::strtok(nullptr, "\n")) {
            float x = 0, y = 0, z = 0;
            unsigned angle = 0;
            if (std::strncmp(line, "press ", 6) == 0) presses = parse_input_script(line + 6), from = now;
            else if (std::sscanf(line, "wide %f", &x) == 1) g_live_widest = x; // the widest picture (widest_here), < 0: as the place asks
            else if (std::sscanf(line, "walk %f %f %f", &x, &y, &z) == 3) walk_x = static_cast<int>(x), walk_y = static_cast<int>(y), walk_until = now + z;
            else if (std::strncmp(line, "display ", 8) == 0) {
                if (const auto d = mhf::psp::parse_screen_display(line + 8)) g_live_display = static_cast<int>(*d);
            }
            else if (std::strcmp(line, "exits") == 0) {
                for (const StageExit &e : stage_exits(m, p != 0 ? m.load16(p + kObjectArea) : std::uint16_t{0})) {
                    std::fprintf(stderr, "[live p%d] exit to %u at %.0f %.0f %.0f radius %.0f\n", g_live_player, e.to, static_cast<double>(e.x),
                                 static_cast<double>(e.y), static_cast<double>(e.z), static_cast<double>(e.radius));
                }
            }
            else if (std::strcmp(line, "shot") == 0) mhf::psp::dump_display(rt, base.string() + ".png");
            else if (p != 0 && std::sscanf(line, "put %f %f %f %u", &x, &y, &z, &angle) == 4) {
                m.store32(p + 0x200, std::bit_cast<std::uint32_t>(x));
                m.store32(p + 0x204, std::bit_cast<std::uint32_t>(y));
                m.store32(p + 0x208, std::bit_cast<std::uint32_t>(z));
                m.store32(p + 0x1F4, angle);
            }
        }
        const mhf::psp::Program *task = rt.active_overlay_at(*region::mh_wiki_lobby_overlay_address + 0x1000);
        const auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(m.load32(a)); };
        std::fprintf(stderr, "[live p%d] %.1f s %s at %.0f,%.0f,%.0f angle %u area %u quest %u\n", g_live_player, now,
                     task != nullptr ? std::string(task->name).c_str() : "-", p != 0 ? static_cast<double>(f32(p + 0x200)) : 0.0,
                     p != 0 ? static_cast<double>(f32(p + 0x204)) : 0.0, p != 0 ? static_cast<double>(f32(p + 0x208)) : 0.0,
                     p != 0 ? m.load32(p + 0x1F4) : 0u, p != 0 ? m.load16(p + kObjectArea) : 0u,
                     m.contains(sys + kGameSysQuestChoice, 2) ? m.load16(sys + kGameSysQuestChoice) : 0u);
    }
}

// MHF_PARTY=<players> (with MHF_BOOT and MHF_AUTO_ALL=1): that many players of this run into one quest, through the online
// Gathering Hall. All go into hall 1; player 1 takes the first high rank quest at the counter and posts it for four; the others
// join at the board and are ready at the way out; then player 1 departs. The hunters are put to each place (found 2026-12-17
// with MHF_LIVE), and a step ends by what the game or the other players have done.
std::atomic<int> g_party_in_hall{0}, g_party_posted{0}, g_party_ready{0};
void party_frame(Runtime &rt) {
    static const int players = std::getenv("MHF_PARTY") != nullptr ? std::atoi(std::getenv("MHF_PARTY")) : 0;
    if (players < 2 || &rt != g_auto_rt || g_live_player < 1 || g_live_player > players) return;
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value() && region::mh_game_sys.has_value()) {
        namespace buttons = mhf::psp::buttons;
        enum Step { kVillage, kDoor, kHall, kCounter, kPost, kBoard, kJoined, kReady, kDepart, kDone };
        constexpr std::uint16_t kVillageArea = 139, kHallArea = 85;
        static thread_local int step = kVillage;
        static thread_local double since = 0;
        if (step == kDone) return;
        auto &m = rt.memory();
        const double now = static_cast<double>(rt.now_us()) / 1e6;
        const int me = g_live_player;
        const auto next = [&](int to, const char *what) {
            step = to, since = now, g_auto_buttons = 0;
            std::fprintf(stderr, "[party p%d] %.1f s %s\n", me, now, what);
        };
        const mhf::psp::Program *task = rt.active_overlay_at(*region::mh_wiki_lobby_overlay_address + 0x1000);
        const std::string_view name = task != nullptr ? std::string_view(task->name) : std::string_view();
        if (name.ends_with("_ovl_game_task")) return next(kDone, "in the quest");
        if (!name.ends_with("_ovl_lobby_task")) return;
        const std::uint32_t p = local_player(m);
        if (p == 0) return;
        const auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(m.load32(a)); };
        if (f32(p + 0x200) == 0.0f && f32(p + 0x208) == 0.0f) return;
        const auto put = [&](float x, float y, float z) {
            m.store32(p + 0x200, std::bit_cast<std::uint32_t>(x));
            m.store32(p + 0x204, std::bit_cast<std::uint32_t>(y));
            m.store32(p + 0x208, std::bit_cast<std::uint32_t>(z));
            m.store32(p + 0x1F4, 32768);
        };
        const std::uint16_t area = m.load16(p + kObjectArea);
        const std::uint32_t sys = m.load32(*region::mh_game_sys);
        const bool chosen = m.contains(sys + kGameSysQuestChoice, 2) && m.load16(sys + kGameSysQuestChoice) > 1;
        const double t = now - since;
        const auto at = [&](double when) { return t >= when && t < when + 0.2; };            // one press
        const auto every = [&](double from, double gap) { return t >= from && std::fmod(t - from, gap) < 0.2; }; // again and again
        const float aside = 40.0f * static_cast<float>(me - 2);
        std::uint32_t down = 0;
        if (step == kVillage) {
            if (area != kVillageArea || t < 0.5 || (me > 1 && g_party_in_hall.load() == 0)) return;
            put(9076.0f, -704.0f, 9156.0f);
            return next(kDoor, "at the hall's door");
        } else if (step == kDoor) {
            if (area == kHallArea) {
                g_party_in_hall.fetch_add(1);
                return next(kHall, "in the hall");
            }
            // The game puts the hunter back to the village's start once more after loading: to the door again, from the first.
            if (area == kVillageArea && std::hypot(f32(p + 0x200) - 9076.0f, f32(p + 0x208) - 9156.0f) > 300.0f) {
                put(9076.0f, -704.0f, 9156.0f);
                since = now;
                return;
            }
            if (at(0.8 + 0.4 * me)) down = buttons::kCircle; // online
            else if (every(4.0 + 0.4 * me, 1.5)) down = buttons::kCross; // hall 1
            if (t > 20.0) return next(kVillage, "no hall, again");
        } else if (step == kHall) {
            if (t < 1.0) return;
            if (me == 1) {
                if (g_party_in_hall.load() < players) return;
                put(4100.0f, 5.0f, 5350.0f);
                return next(kCounter, "all in the hall, to the counter");
            }
            if (g_party_posted.load() == 0) return;
            put(4500.0f + aside, 5.0f, 4600.0f);
            return next(kBoard, "to the board");
        } else if (step == kCounter) {
            if (chosen) return next(kPost, "a quest is chosen");
            if (every(0.6, 1.2)) down = buttons::kCross;
        } else if (step == kPost) {
            // The fee, yes, "recruit hunters", then the sheet: up to its last line, confirm, and the text after it.
            // On the sheet's first line Cross does nothing: one too many is right, one too few is not.
            if ((every(1.5, 1.5) && t < 9.5) || at(11.5) || at(14.0) || at(15.0)) down = buttons::kCross;
            if (at(10.5)) down = buttons::kUp;
            if (t > 16.0) {
                g_party_posted.store(1);
                return next(kReady, "the quest is posted");
            }
        } else if (step == kBoard) {
            if (chosen) return next(kJoined, "joined the quest");
            if (at(0.5 + 0.5 * me)) down = buttons::kSquare;
            else if (every(3.0 + 0.5 * me, 1.3)) down = buttons::kCross;
            if (t > 25.0) return next(kHall, "not joined, again");
        } else if (step == kJoined) {
            if (every(1.0, 1.0) && t < 4.0) down = buttons::kCross; // the text after joining
            if (at(4.2) || at(4.9) || at(5.6)) down = buttons::kCircle; // another hunter's card, when Cross opened one
            if (t > 6.2) {
                put(5450.0f + 0.5f * aside, 5.0f, 4330.0f);
                return next(kReady, "to the way out");
            }
        } else if (step == kReady && me > 1) {
            if (at(1.0)) down = buttons::kSquare;
            if (t > 2.5 && t < 2.6) {
                static thread_local bool told = false;
                if (!told) told = true, g_party_ready.fetch_add(1), std::fprintf(stderr, "[party p%d] %.1f s ready\n", me, now);
            }
        } else if (step == kReady) {
            if (g_party_ready.load() < players - 1) return;
            put(5480.0f, 5.0f, 4330.0f);
            return next(kDepart, "all are ready, off");
        } else if (step == kDepart) {
            if (at(1.0)) down = buttons::kSquare;
            else if (every(3.0, 1.5)) down = buttons::kCross;
            if (t > 20.0) return next(kReady, "not off, again");
        }
        g_auto_buttons = down;
    } else {
        (void)rt;
    }
}

// MHF_LOOK (look_bot.hpp): the camera turned as a player does. Not while the autopilot goes through a menu.
void look_frame(Runtime &rt) {
    if (mhf::mhfu::look_level() <= 0) return;
    bool quest = false;
    if constexpr (region::mh_task_overlay_code.has_value()) quest = quest_overlay_at(rt, *region::mh_task_overlay_code);
    const std::uint32_t hunter = local_player(rt.memory());
    const bool may = g_abandon_at < 0 && (g_auto_buttons & mhf::psp::buttons::kStart) == 0;
    rt.state<mhf::mhfu::LookDriver>().frame(rt, g_live_player, quest, hunter != 0 ? hunter_view_camera(rt, hunter) : 0,
                                            1.0 / (30.0 * mhf::mhfu::logic_rate::factor(rt)), may);
}

void director_frame(Runtime &rt);
void trace_hunter(Runtime &rt) {
    music_frame(rt);
    boot_frame(rt);
    fast_quest_frame(rt);
    party_frame(rt);
    autopilot_frame(rt);
    autotest_frame(rt);
    live_frame(rt); // its presses win
    look_frame(rt);
    director_frame(rt);
    static const bool on = std::getenv("MHF_TRACE_HUNTER") != nullptr; // the same for every game
    if (!on) return;
    const std::uint64_t n = ++rt.state<HunterTrace>().frames;
    auto &m = rt.memory();
    const std::uint32_t p = local_player(m);
    if (p == 0) return;
    const auto f = [&](std::uint32_t off) { return std::bit_cast<float>(m.load32(p + off)); };
    std::fprintf(stderr, "[trace] %llu t=%.3f vb=%u pos %.2f %.2f %.2f m90 %.3f m94 %.3f mD4 %.3f m9C %.3f\n",
                 static_cast<unsigned long long>(n), static_cast<double>(rt.now_us()) / 1e6, rt.vblank_rate(),
                 f(0x200), f(0x204), f(0x208), f(0x90), f(0x94), f(0xD4), f(0x9C));
}

// The stick's push for the aim along an axis, -1 to 1. Squared, so that a light push makes a fine correction.
float aim_push(float axis) {
    const float push = stick_push(axis);
    return std::copysign(push * push, axis);
}

// Moves the aim by a push along each axis (right and down positive, 1 as a frame of the d-pad). False when the hunter is
// not aiming.
bool move_aim(Runtime &rt, AnalogCamera &cam, bool bow, float x, float y) {
    auto &memory = rt.memory();
    const std::uint32_t player = local_player(memory);
    const bool aiming = player != 0u && (memory.load8(player + kPlayerAimScope) != 0u ||
                                         (bow && (mhf::psp::controller_state(rt).buttons & mhf::psp::buttons::kRTrigger) != 0u));
    if (!aiming) {
        cam.aim_turn_rest = cam.aim_raise_rest = 0.0f;
        return false;
    }
    // Left turns the aim up the angle, as the d-pad's Left; a turn and a raise too small for a whole step carry over.
    const float turn = -x * kAimTurnPerPush + cam.aim_turn_rest;
    // Keep a stationary axis still: rounding its carried half-step again would reverse the last step.
    const long whole_turn = x == 0.0f ? 0L : std::lround(turn);
    cam.aim_turn_rest = turn - static_cast<float>(whole_turn);
    if (whole_turn != 0) {
        const auto yaw = static_cast<std::uint16_t>(memory.load16(player + kPlayerAimYaw) + static_cast<std::uint16_t>(whole_turn));
        memory.store16(player + kPlayerAimYaw, yaw);
        memory.store16(player + kPlayerAimYawCopy, yaw);
    }
    const float raise = -y * kAimRaisePerPush + cam.aim_raise_rest;
    const long whole_raise = y == 0.0f ? 0L : std::lround(raise);
    cam.aim_raise_rest = raise - static_cast<float>(whole_raise);
    if (whole_raise != 0) {
        const int height = std::clamp(static_cast<int>(static_cast<std::int8_t>(memory.load8(player + kPlayerAimHeight))) +
                                          static_cast<int>(whole_raise), -kAimHeightMost, kAimHeightMost);
        memory.store8(player + kPlayerAimHeight, static_cast<std::uint8_t>(static_cast<std::int8_t>(height)));
    }
    return true;
}

// --widescreen. The game's 3D camera keeps its aspect ratio (width over height) at camera + 8, which the projection reads
// for every picture. The two functions that set a camera up store the PSP's 480:272 there (built with lui/ori in v0);
// their call patches (the region map's mh_camera_aspect_made and mh_camera_aspect_reset) put the window's shape in v0
// instead. The main camera (EU 0x09998D30, JP 0x09994A70) is set up again whenever a screen or a zone loads; the game
// can set up others in between. Every camera set up is remembered, and at every host poll each one that still holds
// 480:272 or a shape put there before gets the wanted shape, so a change of window or setting applies at once, also to
// a camera the game reset itself. The camera's update builds its projection again only when camera + 12 differs from
// the copy it keeps at camera + 16 (the copy is taken as it builds it), so a shape written from outside also changes
// that copy: the next update builds the projection with the new shape. The GL backend stretches the picture to the
// same shape (gl_backend.cpp).
constexpr std::uint32_t kCameraNear = 0;               // float, the nearest the camera draws (wide_place.hpp)
constexpr std::uint32_t kCameraAspect = 8;             // float
constexpr std::uint32_t kCameraBuilt = 12;             // float, read by the projection
constexpr std::uint32_t kCameraBuiltCopy = 16;         // float, kCameraBuilt as the projection was last built
constexpr std::uint32_t kCameraEye = 32, kCameraTarget = 48, kCameraViewEye = 2880, kCameraViewTarget = 2896;
constexpr std::uint32_t kPspAspectBits = 0x3FE1E1E2u;  // 480 / 272, as the game builds it
struct Widescreen {
    std::atomic<std::uint32_t> wanted_aspect{kPspAspectBits}; // from the frontend at every poll
    std::vector<std::uint32_t> cameras;                        // the cameras set up so far (the latest last)
    std::vector<std::uint32_t> aspects_put;                    // the shapes put into them so far (wider than 480:272)
};

// The near plane for a shape, only over the game's own or the one for the shape the camera had.
void set_camera_near(psprecomp::GuestMemory &memory, std::uint32_t camera, std::uint32_t shape_before, std::uint32_t shape) {
    const float now = std::bit_cast<float>(memory.load32(camera + kCameraNear));
    if (now != mhf::mhfu::kGameNear && now != mhf::mhfu::near_for(std::bit_cast<float>(shape_before))) return;
    memory.store32(camera + kCameraNear, std::bit_cast<std::uint32_t>(mhf::mhfu::near_for(std::bit_cast<float>(shape))));
}

void set_camera_aspect(Runtime &rt, Context &ctx, std::uint32_t camera) {
    Widescreen &ws = rt.state<Widescreen>();
    const std::uint32_t wanted = ws.wanted_aspect.load();
    ctx.gpr[2] = wanted; // v0: what the next instruction stores at camera + 8
    set_camera_near(rt.memory(), camera, kPspAspectBits, wanted); // the game has just put its own there
    std::erase(ws.cameras, camera);
    ws.cameras.push_back(camera);
    if (ws.cameras.size() > 16) ws.cameras.erase(ws.cameras.begin()); // the oldest: long gone
    if (wanted != kPspAspectBits && std::find(ws.aspects_put.begin(), ws.aspects_put.end(), wanted) == ws.aspects_put.end()) {
        if (ws.aspects_put.empty()) {
            std::fprintf(stderr, "[mhfu] widescreen: the camera at %08X draws at %.3f:1\n", camera, std::bit_cast<float>(wanted));
        }
        ws.aspects_put.push_back(wanted);
    }
}
void on_camera_aspect_made(Runtime &rt, Context &ctx) { set_camera_aspect(rt, ctx, ctx.gpr[16]); }  // s0 is the camera
void on_camera_aspect_reset(Runtime &rt, Context &ctx) { set_camera_aspect(rt, ctx, ctx.gpr[4]); }  // a0 is the camera

// The camera's culling planes (view space, through the eye, the game draws characters and props only inside them),
// made at every update (call patch mh_camera_aspect_culling, right after). The game makes the side planes from the
// field of view alone, a little wider than the PSP's picture, and the top and bottom ones from those divided by the
// aspect ratio: with a wider shape the sides stay where they were (what the picture shows past them, an NPC, a post,
// is left out) and the top and bottom close in. With a wider shape than 480:272 the planes are made again as the PSP
// has them, the sides then widened by as much as the picture: everything keeps the margin it has on the PSP.
constexpr std::uint32_t kCameraCullLeft = 3408, kCameraCullRight = 3424, kCameraCullTop = 3440, kCameraCullBottom = 3456;
void director_view(Runtime &rt, std::uint32_t camera); // MHF_DIRECTOR_CAM, below
void on_camera_aspect_culling(Runtime &rt, Context &ctx) {
    auto &memory = rt.memory();
    const std::uint32_t camera = ctx.gpr[16]; // s0
    director_view(rt, camera);
    if (!memory.contains(camera + kCameraAspect, 4) ||
        !memory.contains(camera + kCameraCullLeft, kCameraCullBottom + 16 - kCameraCullLeft)) {
        return;
    }
    const float aspect = std::bit_cast<float>(memory.load32(camera + kCameraAspect));
    const float psp = std::bit_cast<float>(kPspAspectBits);
    if (!(aspect > psp * 1.001f) || aspect > 16.0f) return;
    // The right plane's normal is (cos a, 0, sin a) for a side half-angle a (the view looks down -z): tan a = z / x.
    const float x = std::bit_cast<float>(memory.load32(camera + kCameraCullRight));
    const float z = std::bit_cast<float>(memory.load32(camera + kCameraCullRight + 8));
    if (!(x > 1e-4f) || !(z > 0.0f)) return;
    const float side = z / x * (aspect / psp); // tan of the side half-angle, widened with the picture
    const float up = z / x / psp;              // tan of the top half-angle, as on the PSP
    const auto put = [&](std::uint32_t plane, float nx, float ny, float nz) {
        memory.store32(camera + plane, std::bit_cast<std::uint32_t>(nx));
        memory.store32(camera + plane + 4, std::bit_cast<std::uint32_t>(ny));
        memory.store32(camera + plane + 8, std::bit_cast<std::uint32_t>(nz));
    };
    const float side_len = std::sqrt(1.0f + side * side), up_len = std::sqrt(1.0f + up * up);
    put(kCameraCullLeft, -1.0f / side_len, 0.0f, side / side_len);
    put(kCameraCullRight, 1.0f / side_len, 0.0f, side / side_len);
    put(kCameraCullTop, 0.0f, 1.0f / up_len, up / up_len);
    put(kCameraCullBottom, 0.0f, -1.0f / up_len, up / up_len);
}

// Director camera for watching the test autopilot (MHF_DIRECTOR_CAM=1, player 1, only in quests): a calm view from
// higher up and further away that keeps the hunter and the large monster it fights in the picture, like a drone over
// a match. The camera (US 0x09998E70, the main one) keeps its eye at +32 and what it looks at at +48 (float x, y, z;
// the target is the hunter, 170 above the feet, the eye about 490 behind and 30 lower), and copies of both at +2880
// and +2896 that the view matrix is built from (found 2026-12-13, US: the camera's update 0x08815384 makes the up
// vector from +32/+48 (0x08815D84), then the view from +2880/+2896 (0x08814268)). The update first builds the
// projection again when +12 differs from +16 (the widescreen's trick), and the culling hook (mh_camera_aspect_culling)
// runs there, before the view: so at every frame the copy is made to differ, and the hook puts the director's eye and
// target in all four. The game's own camera logic keeps running underneath (it may start from the director's eye; the
// hunter's movement does not depend on it, the autopilot steers by the hunter's facing).
// The eye goes to the side of the line from the hunter to the monster (MHF_DIRECTOR_ANGLE degrees off it, default
// 40, the side nearer to where the camera is), looks at a point between the two (nearer the hunter), and moves away
// as they part. All of it follows smoothly (MHF_DIRECTOR_SMOOTH seconds, default 0.8, the time to close most of the
// gap), the turn at most 45 degrees a second; it jumps only when the zone changes or the hunter is put elsewhere.
// MHF_DIRECTOR_DIST (default 1300) is the nearest the eye comes (horizontally, from that point), MHF_DIRECTOR_HEIGHT
// (default 1700) how high it is above it then (it keeps the angle as it moves further away): steep enough to look over
// the walls of a zone. Without a monster in the hunter's zone, it keeps its side and follows the hunter from 0.7 times
// as far. Every 10 seconds a [director] line; "frames without" counts the game frames drawn without its view (a zone
// loading counts too).
// MHF_DIRECTOR_ORBIT=<degrees a second> looks around instead, for checking how the walls of a zone are drawn: around the
// hunter as steadily as that, from where a player's camera is (490 behind, 30 lower than the point looked at), whatever
// monsters do; a [director] line each second says where.
struct DirectorCamera {
    bool on = false;
    float dist = 1300.0f, height = 1700.0f, smooth = 0.8f, angle = 0.7f;
    std::uint32_t camera = 0;     // the camera it moves (the one looking at the hunter)
    bool placed = false;          // the smoothed values hold a view (false: the next frame jumps there)
    std::uint16_t zone = 0xFFFF;  // the hunter's zone at the last frame
    double last = 0.0;            // the game's clock at the last frame, seconds
    float fx = 0, fy = 0, fz = 0; // the point looked at
    float yaw = 0;                // where the eye looks, radians (atan2 of x, z)
    float range = 0;              // the eye's horizontal distance from the point
    int side = 0;                 // which side of the hunter-monster line the eye keeps (-1, 1; 0 not chosen)
    float hx = 0, hz = 0;         // where the hunter was at the last frame
    std::uint64_t views = 0, views_seen = 0, missed = 0; // views put, as of the last game frame, frames without
    bool flipped = false;         // the last game frame had the projection built again (a view was due)
};

float env_float(const char *name, float fallback) {
    const char *e = std::getenv(name);
    return e != nullptr && *e != '\0' ? static_cast<float>(std::atof(e)) : fallback;
}

// The large monster the camera keeps in the picture: the nearest living one in the hunter's zone (0: none).
std::uint32_t director_monster(const psprecomp::GuestMemory &m, std::uint16_t zone, float hx, float hz) {
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value()) {
        const std::uint32_t table = *region::mh_wiki_lobby_overlay_address + kTaskLargeMonsters;
        std::uint32_t best = 0;
        float best_d = 1e30f;
        for (std::uint32_t i = 0; i < 3; ++i) {
            const std::uint32_t e = m.load32(table + i * 4);
            if (e == 0 || !m.contains(e, kObjectHealthMost + 2)) continue;
            if (static_cast<std::int16_t>(m.load16(e + kObjectHealthMost)) < kLargeHealth ||
                static_cast<std::int16_t>(m.load16(e + kObjectHealth)) <= 0 || m.load16(e + kObjectArea) != zone) {
                continue;
            }
            const float d = std::hypot(std::bit_cast<float>(m.load32(e + kObjectPosition)) - hx,
                                       std::bit_cast<float>(m.load32(e + kObjectPosition + 8)) - hz);
            if (d < best_d) best = e, best_d = d;
        }
        return best;
    } else {
        (void)m, (void)zone, (void)hx, (void)hz;
        return 0;
    }
}

// Whether the director moves the camera now: on, player 1, in a quest (the game task overlay), the hunter placed.
std::uint32_t director_hunter(Runtime &rt) {
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value()) {
        const mhf::psp::Program *task = rt.active_overlay_at(*region::mh_wiki_lobby_overlay_address + 0x1000);
        if (task == nullptr || !std::string_view(task->name).ends_with("_ovl_game_task")) return 0;
        const std::uint32_t p = local_player(rt.memory());
        if (p == 0) return 0;
        const float x = std::bit_cast<float>(rt.memory().load32(p + kObjectPosition));
        const float z = std::bit_cast<float>(rt.memory().load32(p + kObjectPosition + 8));
        return x == 0.0f && z == 0.0f ? 0 : p;
    } else {
        (void)rt;
        return 0;
    }
}

// Once a game frame (on_draw_wait): find the camera looking at the hunter and have its next update build the
// projection again, so that the culling hook below runs before the view is built.
void director_frame(Runtime &rt) {
    DirectorCamera &dc = rt.state<DirectorCamera>();
    static const bool on = [&] {
        const char *e = std::getenv("MHF_DIRECTOR_CAM");
        return e != nullptr && std::atoi(e) != 0;
    }();
    if (!on || &rt != g_auto_rt) return;
    if (!dc.on) {
        dc.on = true;
        dc.dist = std::max(env_float("MHF_DIRECTOR_DIST", 1300.0f), 100.0f);
        dc.height = env_float("MHF_DIRECTOR_HEIGHT", 1700.0f);
        dc.smooth = std::max(env_float("MHF_DIRECTOR_SMOOTH", 0.8f), 0.05f);
        dc.angle = std::clamp(env_float("MHF_DIRECTOR_ANGLE", 40.0f), 0.0f, 90.0f) * 0.017453293f;
        std::fprintf(stderr, "[director] on: distance %.0f, height %.0f, smooth %.2f s, angle %.0f deg\n", dc.dist,
                     dc.height, dc.smooth, dc.angle * 57.29578f);
    }
    auto &m = rt.memory();
    const std::uint32_t p = director_hunter(rt);
    if (p == 0) {
        dc.placed = dc.flipped = false;
        return;
    }
    const float hx = std::bit_cast<float>(m.load32(p + kObjectPosition));
    const float hz = std::bit_cast<float>(m.load32(p + kObjectPosition + 8));
    const auto looks_at_hunter = [&](std::uint32_t c) {
        return m.contains(c, kCameraViewTarget + 12) &&
               std::hypot(std::bit_cast<float>(m.load32(c + kCameraTarget)) - hx,
                          std::bit_cast<float>(m.load32(c + kCameraTarget + 8)) - hz) < 300.0f;
    };
    if (dc.camera == 0 || !m.contains(dc.camera, kCameraViewTarget + 12)) {
        dc.camera = 0;
        for (const std::uint32_t c : rt.state<Widescreen>().cameras) {
            if (looks_at_hunter(c)) dc.camera = c; // the latest set up wins
        }
        if (dc.camera == 0) return;
        std::fprintf(stderr, "[director] the camera at %08X\n", dc.camera);
    }
    // A frame in a quest without the director's view (the game's own camera, or none, was drawn): counted for the log.
    if (dc.flipped && dc.views == dc.views_seen) ++dc.missed;
    dc.views_seen = dc.views;
    dc.flipped = true;
    m.store32(dc.camera + kCameraBuiltCopy, m.load32(dc.camera + kCameraBuilt) ^ 1u); // build the projection again
}

float wrap_angle(float a) {
    constexpr float kPi = 3.14159265f;
    while (a > kPi) a -= 2.0f * kPi;
    while (a < -kPi) a += 2.0f * kPi;
    return a;
}

// In the camera's update, before it builds the view (the culling hook): the director's eye and target.
void director_view(Runtime &rt, std::uint32_t camera) {
    DirectorCamera &dc = rt.state<DirectorCamera>();
    if (!dc.on || camera != dc.camera || &rt != g_auto_rt) return;
    auto &m = rt.memory();
    const std::uint32_t p = director_hunter(rt);
    if (p == 0 || !m.contains(camera, kCameraViewTarget + 12)) return;
    const auto f32 = [&](std::uint32_t a) { return std::bit_cast<float>(m.load32(a)); };
    const double now = static_cast<double>(rt.now_us()) / 1e6;
    const float dt = static_cast<float>(std::clamp(now - dc.last, 0.0, 0.1));
    dc.last = now;
    const float hx = f32(p + kObjectPosition), hy = f32(p + kObjectPosition + 4), hz = f32(p + kObjectPosition + 8);
    const std::uint16_t zone = m.load16(p + kObjectArea);
    // A new zone, or the hunter put somewhere else (the autopilot's teleports): jump there.
    if (zone != dc.zone || std::hypot(hx - dc.hx, hz - dc.hz) > 1000.0f) dc.placed = false, dc.side = 0;
    dc.zone = zone;
    dc.hx = hx, dc.hz = hz;

    // Where the game's camera looks from (it has just written its own view): the side to start from.
    const float game_yaw = std::atan2(f32(camera + kCameraTarget) - f32(camera + kCameraEye),
                                      f32(camera + kCameraTarget + 8) - f32(camera + kCameraEye + 8));
    const float yaw_now = dc.placed ? dc.yaw : game_yaw;
    constexpr float kLift = 150.0f; // the point looked at: about the hunter's chest
    // Only the hunter: nearer (and lower, at the same angle), where a narrow zone shows less of what lies past it.
    float fx = hx, fy = hy + kLift, fz = hz, range = dc.dist * 0.7f, yaw = yaw_now;
    static const float orbit = env_float("MHF_DIRECTOR_ORBIT", 0.0f) * 0.017453293f;
    const std::uint32_t monster = orbit != 0.0f ? 0u : director_monster(m, zone, hx, hz);
    if (monster != 0 && m.load8(monster + 0x298) == 6) { // its entrance (Akantor, Ukanlos) has the game's own camera: the two would take turns
        dc.placed = false;
        return;
    }
    float apart = 0.0f;
    if (monster != 0) {
        const float mx = f32(monster + kObjectPosition), my = f32(monster + kObjectPosition + 4);
        const float mz = f32(monster + kObjectPosition + 8);
        apart = std::hypot(mx - hx, mz - hz);
        if (apart < 3500.0f) { // further apart, the monster is out of the fight: follow the hunter
            fx = hx + (mx - hx) * 0.4f, fy = hy + (my - hy) * 0.4f + kLift, fz = hz + (mz - hz) * 0.4f;
            // At the side of the line, far enough back for both (and the monster's size) to fit the picture.
            range = std::max(dc.dist, 0.95f * apart + 500.0f);
            const float line = std::atan2(mx - hx, mz - hz);
            if (apart > 150.0f) { // too close together, the line's direction jumps about: keep the yaw
                const float a = wrap_angle(line + dc.angle - yaw_now), b = wrap_angle(line - dc.angle - yaw_now);
                if (dc.side == 0) dc.side = std::abs(a) <= std::abs(b) ? 1 : -1;
                // The other side only once it is much nearer (the monster ran past the hunter).
                const float mine = dc.side > 0 ? a : b, other = dc.side > 0 ? b : a;
                if (std::abs(other) + 1.2f < std::abs(mine)) dc.side = -dc.side;
                yaw = yaw_now + (dc.side > 0 ? a : b);
            }
        }
    }
    range = std::min(range, 4000.0f);
    if (!dc.placed) {
        dc.placed = true;
        dc.fx = fx, dc.fy = fy, dc.fz = fz, dc.range = range, dc.yaw = yaw;
    } else {
        const float k = 1.0f - std::exp(-dt * 3.0f / dc.smooth); // most of the way (95%) in `smooth` seconds
        dc.fx += (fx - dc.fx) * k, dc.fy += (fy - dc.fy) * k, dc.fz += (fz - dc.fz) * k;
        dc.range += (range - dc.range) * k * 0.6f; // the distance slower still
        const float most = 0.785f * dt;            // 45 degrees a second
        dc.yaw = wrap_angle(dc.yaw + std::clamp(wrap_angle(yaw - dc.yaw) * k, -most, most));
    }
    ++dc.views;
    float rise = dc.height * dc.range / dc.dist;
    if (orbit != 0.0f) {
        dc.fx = hx, dc.fy = hy + 170.0f, dc.fz = hz, dc.range = 490.0f;
        dc.yaw = wrap_angle(yaw_now + orbit * dt);
        rise = -30.0f;
    }
    const float eye[3] = {dc.fx - std::sin(dc.yaw) * dc.range, dc.fy + rise, dc.fz - std::cos(dc.yaw) * dc.range};
    const float target[3] = {dc.fx, dc.fy, dc.fz};
    for (std::uint32_t i = 0; i < 3; ++i) {
        m.store32(camera + kCameraEye + i * 4, std::bit_cast<std::uint32_t>(eye[i]));
        m.store32(camera + kCameraViewEye + i * 4, std::bit_cast<std::uint32_t>(eye[i]));
        m.store32(camera + kCameraTarget + i * 4, std::bit_cast<std::uint32_t>(target[i]));
        m.store32(camera + kCameraViewTarget + i * 4, std::bit_cast<std::uint32_t>(target[i]));
    }
    static double log_at = 0;
    if (now >= log_at) {
        log_at = now + (orbit != 0.0f ? 1.0 : 10.0);
        if (orbit != 0.0f) std::fprintf(stderr, "[director] at zone %u %.0f %.0f %.0f yaw %.0f\n", zone, hx, hy, hz, dc.yaw * 57.29578f);
        else std::fprintf(stderr,
                     "[director] %.1f s zone %u monster %s apart %.0f range %.0f yaw %.0f deg, frames without %llu\n", now,
                     zone, monster != 0 ? "yes" : "no", apart, dc.range, dc.yaw * 57.29578f,
                     static_cast<unsigned long long>(dc.missed));
    }
}

// The camera drawn that looks at the hunter (player 1's main camera, the one the director moves too), 0 when none is:
// the stick goes by its view (the fighting bot reads its eye and target). Kept while it still looks at the hunter.
std::uint32_t hunter_view_camera(Runtime &rt, std::uint32_t hunter) {
    struct HunterView {
        std::uint32_t camera = 0;
    };
    auto &m = rt.memory();
    const float hx = std::bit_cast<float>(m.load32(hunter + kObjectPosition));
    const float hz = std::bit_cast<float>(m.load32(hunter + kObjectPosition + 8));
    const auto looks_at_hunter = [&](std::uint32_t c) {
        return m.contains(c, kCameraViewTarget + 12) &&
               std::hypot(std::bit_cast<float>(m.load32(c + kCameraTarget)) - hx,
                          std::bit_cast<float>(m.load32(c + kCameraTarget + 8)) - hz) < 600.0f;
    };
    std::uint32_t &camera = rt.state<HunterView>().camera;
    if (camera != 0 && looks_at_hunter(camera)) return camera;
    camera = 0;
    for (const std::uint32_t c : rt.state<Widescreen>().cameras) {
        if (looks_at_hunter(c)) camera = c; // the latest set up wins
    }
    return camera;
}

// The widest picture for where the game is (wide_place.hpp).
float widest_here(Runtime &rt) {
    if (g_live_widest >= 0.0f) return g_live_widest;
    if constexpr (region::mh_wiki_lobby_overlay_address.has_value()) {
        struct Here {
            mhf::mhfu::WidePlace place;
            float last = -1.0f;
            double log_at = 0.0;
        };
        Here &here = rt.state<Here>();
        const mhf::psp::Program *task = rt.active_overlay_at(*region::mh_wiki_lobby_overlay_address + 0x1000);
        const bool village = task != nullptr && std::string_view(task->name).ends_with("_ovl_lobby_task");
        const std::uint32_t p = village ? local_player(rt.memory()) : 0;
        const double now = static_cast<double>(rt.now_us()) / 1e6;
        // How far from the hunter the picture looks. In the village's scenes the camera's own target stays at the
        // hunter; only the copy the view is built from goes over the village.
        float apart = -1.0f;
        if (const std::uint32_t camera = p != 0 ? hunter_view_camera(rt, p) : 0; camera != 0) {
            const auto f32 = [&](std::uint32_t at) { return std::bit_cast<float>(rt.memory().load32(at)); };
            apart = std::hypot(f32(camera + kCameraViewTarget) - f32(p + kObjectPosition), f32(camera + kCameraViewTarget + 8) - f32(p + kObjectPosition + 8));
        }
        const float widest = here.place.widest(now, village, apart);
        static const bool log = std::getenv("MHF_WIDE_LOG") != nullptr;
        if (log && (widest != here.last || now >= here.log_at)) {
            here.log_at = now + 1.0;
            std::fprintf(stderr, "[wide] %.1f s at most %.2f: %s, looks %.0f from the hunter, area %u\n", now, static_cast<double>(widest),
                         village ? "village" : "elsewhere", static_cast<double>(apart), p != 0 ? rt.memory().load16(p + kObjectArea) : 0u);
        }
        here.last = widest;
        return widest;
    } else {
        (void)rt;
        return 0.0f;
    }
}

// At every host poll: the shape the frontend wants, into every remembered camera that holds 480:272 or a shape put there
// before. A camera holding anything else is left alone (the game set it itself, or that memory is something else now).
void keep_camera_aspect(Runtime &rt, float aspect) {
    Widescreen &ws = rt.state<Widescreen>();
    const std::uint32_t wanted = aspect > 0.0f ? std::bit_cast<std::uint32_t>(aspect) : kPspAspectBits;
    ws.wanted_aspect = wanted;
    if (wanted != kPspAspectBits && std::find(ws.aspects_put.begin(), ws.aspects_put.end(), wanted) == ws.aspects_put.end()) {
        ws.aspects_put.push_back(wanted);
    }
    auto &memory = rt.memory();
    for (const std::uint32_t camera : ws.cameras) {
        if (!memory.contains(camera + kCameraAspect, kCameraBuiltCopy - kCameraAspect + 4)) continue;
        const std::uint32_t now = memory.load32(camera + kCameraAspect);
        if (now == wanted) continue;
        if (now == kPspAspectBits || std::find(ws.aspects_put.begin(), ws.aspects_put.end(), now) != ws.aspects_put.end()) {
            memory.store32(camera + kCameraAspect, wanted);
            set_camera_near(memory, camera, now, wanted);
            memory.store32(camera + kCameraBuiltCopy, memory.load32(camera + kCameraBuilt) ^ 1u); // build it again
        }
    }
}

void on_camera_buttons_copied(Runtime &rt, Context &ctx) {
    AnalogCamera &cam = rt.state<AnalogCamera>();
    if (&rt == g_auto_rt) g_fight_camera = ctx.gpr[kRegS0];
    if (mhf::mhfu::look_level() > 0 && ctx.gpr[kRegA0] == 1u) rt.state<mhf::mhfu::LookDriver>().camera_took_pad(ctx.gpr[kRegS0]);
    cam.has_pad = cam.on.load() && ctx.gpr[kRegA0] == 1u; // off: the stick is the d-pad, as on the PSP
    // The mouse's motion since the last frame. It is read every frame, so motion while a menu or a scene had the pad is
    // dropped rather than turning the camera all at once afterwards.
    const auto &pad = mhf::psp::controller_state(rt);
    const double dx = cam.mouse_known ? pad.mouse_x - cam.mouse_last_x : 0.0, dy = cam.mouse_known ? pad.mouse_y - cam.mouse_last_y : 0.0;
    cam.mouse_known = true;
    cam.mouse_last_x = pad.mouse_x;
    cam.mouse_last_y = pad.mouse_y;
    const bool mouse = cam.has_pad && cam.mouse.load();
    cam.mouse_dx = mouse ? static_cast<float>(dx) : 0.0f;
    cam.mouse_dy = mouse ? static_cast<float>(dy) : 0.0f;
    if (!mouse) cam.turn_rest = 0.0f;
    // The camera does not have the pad: the hunter may be aiming, and then the mouse and the stick move the aim. The stick
    // is not the d-pad for the game meanwhile, which would move the aim as well, at full speed.
    bool stick_aims = false;
    if (cam.on.load() && ctx.gpr[kRegA0] != 1u) {
#if defined(MHF_HAS_FRONTEND)
        const mhf::host::ActionState state = mhf::mhfu::action_state(rt);
        const bool bow = state.now == mhf::host::when::kDrawn && state.weapon == mhf::shared::kBowClass;
#else
        const bool bow = false;
#endif
        const float speed = cam.mouse.load() ? cam.mouse_speed.load() / kMousePixelsPerPush : 0.0f, stick = cam.aim_speed.load();
        const auto push = [&](double motion, float axis) {
            return std::clamp(static_cast<float>(motion) * speed, -kMouseMostPush, kMouseMostPush) + aim_push(axis) * stick;
        };
        stick_aims = move_aim(rt, cam, bow, push(dx, pad.right_stick_x), push(dy, pad.right_stick_y));
    }
    mhf::psp::set_stick_presses_dpad(rt, !stick_aims);
    if (!cam.has_pad) return;
    constexpr std::uint32_t kDpad =
        mhf::psp::buttons::kUp | mhf::psp::buttons::kDown | mhf::psp::buttons::kLeft | mhf::psp::buttons::kRight;
    const std::uint32_t from_stick = kDpad & ~mhf::psp::controller_state(rt).dpad_buttons;
    const std::uint32_t copy = ctx.gpr[kRegS0] + kCameraButtons;
    if (!rt.memory().contains(copy, 4)) return;
    rt.memory().store16(copy, static_cast<std::uint16_t>(rt.memory().load16(copy) & ~from_stick));         // held
    rt.memory().store16(copy + 2, static_cast<std::uint16_t>(rt.memory().load16(copy + 2) & ~from_stick)); // pressed
}

// Before the camera tests the turn buttons (its button copy is in a1 as well): the stick, or else the mouse, holds Left
// or Right down.
void on_camera_turn_buttons_test(Runtime &rt, Context &ctx) {
    AnalogCamera &cam = rt.state<AnalogCamera>();
    float x = mhf::psp::controller_state(rt).right_stick_x;
    cam.turn_push = cam.has_pad ? stick_push(x) * cam.turn_speed : 0.0f;
    cam.turn_from_mouse = false;
    if (cam.turn_push == 0.0f && cam.mouse_dx != 0.0f) {
        x = cam.mouse_dx;
        cam.turn_from_mouse = true;
        cam.turn_push = std::min(std::abs(cam.mouse_dx) / kMousePixelsPerPush * cam.mouse_speed, kMouseMostPush);
    } else {
        cam.turn_rest = 0.0f;
    }
    if (cam.turn_push == 0.0f) return;
    const std::uint32_t buttons = ctx.gpr[kRegS4] + kCameraButtons;
    if (!rt.memory().contains(buttons, 2)) return;
    constexpr std::uint32_t kTurn = mhf::psp::buttons::kLeft | mhf::psp::buttons::kRight;
    const std::uint32_t held = (rt.memory().load16(buttons) & ~kTurn) |
                               (x < 0.0f ? mhf::psp::buttons::kLeft : mhf::psp::buttons::kRight);
    rt.memory().store16(buttons, static_cast<std::uint16_t>(held));
    ctx.gpr[kRegA1] = held;
}

// The game has chosen this frame's turn (v1, its sign set by the camera setting): the push scales it. A mouse turn too
// small for a whole step carries its rest to the next frame, so slow motion still turns.
void on_camera_turn_amount_analog(AnalogCamera &cam, Context &ctx) {
    if (cam.turn_push == 0.0f) return;
    const auto amount = static_cast<float>(static_cast<std::int32_t>(ctx.gpr[kRegV1]));
    float turn = amount * cam.turn_push;
    if (cam.mouse_dx != 0.0f) {
        if ((cam.turn_rest < 0.0f) != (turn < 0.0f)) cam.turn_rest = 0.0f; // the other way: start afresh
        turn += cam.turn_rest;
        cam.turn_rest = turn - static_cast<float>(std::lround(turn));
    }
    ctx.gpr[kRegV1] = static_cast<std::uint32_t>(static_cast<std::int32_t>(std::lround(turn)));
    cam.turn_push = 0.0f;
}

void on_camera_turn_amount_chosen(Runtime &rt, Context &ctx) {
    AnalogCamera &cam = rt.state<AnalogCamera>();
    const bool from_mouse = cam.turn_from_mouse;
    on_camera_turn_amount_analog(cam, ctx);
    // At a higher logic rate a turn per frame (the d-pad's, the stick's) is made in as many shares (logic_rate.hpp);
    // the mouse's is already its motion since the last frame.
    if (from_mouse) return;
    ctx.gpr[kRegV1] = static_cast<std::uint32_t>(
        mhf::mhfu::logic_rate::camera_turn(rt, static_cast<std::int32_t>(ctx.gpr[kRegV1])));
}

using TiltCurve = std::array<CameraView, kTiltCurveLevels.size()>;

// The view on the tilt curve at `pitch` (between the first and last views' pitches): on the segment between two of
// the views, the point the camera looks down from at exactly that angle; above the default view, moved out to its
// distance.
CameraView tilt_curve_view(const TiltCurve &curve, float pitch) {
    std::size_t segment = 0;
    while (segment + 2 < curve.size() && pitch < curve[segment + 1].pitch()) ++segment;
    const CameraView &a = curve[segment], &b = curve[segment + 1];
    // rise(s) / back(s) = tan(pitch), both linear in s.
    const float slope = std::tan(pitch);
    const float back_a = a.preset[kEyeBack], back_b = b.preset[kEyeBack];
    const float denominator = (b.rise() - a.rise()) - slope * (back_b - back_a);
    const float s = denominator != 0.0f ? std::clamp((slope * back_a - a.rise()) / denominator, 0.0f, 1.0f) : 0.0f;
    CameraView view;
    for (std::size_t i = 0; i < view.preset.size(); ++i) view.preset[i] = a.preset[i] + (b.preset[i] - a.preset[i]) * s;
    view.fov = a.fov + (b.fov - a.fov) * s;
    if (pitch > curve[1].pitch()) { // above the default view: its distance and field of view
        const CameraView &level2 = curve[1];
        const float scale = std::hypot(level2.rise(), level2.preset[kEyeBack]) /
                            std::hypot(view.rise(), view.preset[kEyeBack]);
        const float rise = view.rise() * scale;
        view.preset[kEyeBack] *= scale;
        view.preset[kEyeY] = view.preset[kTargetY] + rise;
        view.fov = level2.fov;
    }
    return view;
}

// The camera has picked its preset and field of view from the tilt level. The stick moves the camera along the tilt
// curve, and the level follows to the nearest one. The d-pad still steps the level, and the camera goes to that
// level's own view until the stick tilts again.
void on_camera_tilt_preset_chosen(Runtime &rt, Context &ctx) {
    AnalogCamera &cam = rt.state<AnalogCamera>();
    if (!cam.on.load()) { // off (the in-game menu): the game's own views; on again, the tilt starts afresh
        cam.tilt_known = false;
        return;
    }
    auto &memory = rt.memory();
    const std::uint32_t camera = ctx.gpr[kRegS4];
    const std::uint32_t level_at = ctx.gpr[kRegS0] + kTiltLevel;
    if (!memory.contains(camera + kCameraFov, kCameraPreset + 4u - kCameraFov) || !memory.contains(level_at)) return;
    const std::uint32_t table = memory.load32(camera + kCameraPresetTable);
    const int level = memory.load8(level_at);
    // A camera with a fixed preset of its own is not tilted.
    if (level >= kTiltLevels || memory.load32(camera + kCameraPreset) != tilt_preset(table, level)) return;

    // The field of view the game has just set for its level (it sets it every time, right before this): FUComplete's
    // field of view option rewrites the one of levels 1-4 (issue #105), so the curve takes the game's, not ours.
    const float game_fov = std::bit_cast<float>(memory.load32(camera + kCameraFov));
    if (std::isfinite(game_fov) && game_fov > 0.0f) (level == 0 ? cam.fov_level0 : cam.fov_other) = game_fov;
    std::array<CameraView, kTiltLevels> levels;
    for (int l = 0; l < kTiltLevels; ++l) {
        const std::uint32_t at = tilt_preset(table, l);
        if (!memory.contains(at, kPresetSize)) return;
        for (std::size_t i = 0; i < levels[l].preset.size(); ++i)
            levels[l].preset[i] = std::bit_cast<float>(memory.load32(at + static_cast<std::uint32_t>(i) * 4u));
        levels[l].fov = l == 0 ? cam.fov_level0 : cam.fov_other;
    }
    TiltCurve curve;
    for (std::size_t i = 0; i < curve.size(); ++i) {
        curve[i] = levels[kTiltCurveLevels[i]];
        // The curve needs each view to look down less than the one before (the game's do); otherwise leave the levels.
        if (curve[i].preset[kEyeBack] <= 0.0f || (i > 0 && curve[i].pitch() >= curve[i - 1].pitch())) return;
    }

    if (!cam.tilt_known || level != cam.tilt_level) { // the first frame, or the d-pad stepped
        cam.tilt_known = true;
        cam.tilt_level = level;
        cam.stick_tilted = false;
        cam.tilt_pitch = levels[level].pitch();
    }
    float y = mhf::psp::controller_state(rt).right_stick_y;
    float push = cam.has_pad ? stick_push(y) * cam.tilt_speed : 0.0f;
    bool from_mouse = false;
    if (push == 0.0f && cam.mouse_dy != 0.0f) { // the mouse, when the stick is not tilting: up looks up, as the stick
        y = cam.mouse_dy;
        from_mouse = true;
        push = std::min(std::abs(cam.mouse_dy) / kMousePixelsPerPush * cam.mouse_speed, kMouseMostPush);
    }
    if (push > 0.0f) {
        // Up raises the level (the camera looks from lower down), as the d-pad does, unless the setting reverses it.
        bool reversed = false;
        if constexpr (region::mh_game_sys.has_value()) {
            const std::uint32_t setting = memory.load32(*region::mh_game_sys) + kGameSysCameraSetting;
            reversed = memory.contains(setting) && memory.load8(setting) != 0;
        }
        const float raise = (y < 0.0f) != reversed ? push : -push;
        // The stick tilts by a rate per frame, so at a higher logic rate by a share of it; the mouse by its motion.
        const float per_frame =
            from_mouse ? kTiltPerFrame : kTiltPerFrame / static_cast<float>(mhf::mhfu::logic_rate::factor(rt));
        cam.tilt_pitch = std::clamp(cam.tilt_pitch - raise * per_frame, curve.back().pitch(), curve.front().pitch());
        cam.stick_tilted = true;
        int nearest = 0;
        for (int l = 1; l < kTiltLevels; ++l) {
            if (std::abs(levels[l].pitch() - cam.tilt_pitch) < std::abs(levels[nearest].pitch() - cam.tilt_pitch)) nearest = l;
        }
        cam.tilt_level = nearest;
        memory.store8(level_at, static_cast<std::uint8_t>(nearest));
    }
    if (!cam.stick_tilted) return; // the game's own view of the level

    if (!cam.tilt_preset_block) cam.tilt_preset_block = rt.allocate_kernel_block("analog camera preset", kPresetSize);
    if (!cam.tilt_preset_block) return;
    const float pitch = std::clamp(cam.tilt_pitch, curve.back().pitch(), curve.front().pitch()); // areas differ
    const CameraView view = tilt_curve_view(curve, pitch);
    for (std::size_t i = 0; i < view.preset.size(); ++i) {
        memory.store32(*cam.tilt_preset_block + static_cast<std::uint32_t>(i) * 4u,
                       std::bit_cast<std::uint32_t>(view.preset[i]));
    }
    memory.store32(camera + kCameraPreset, *cam.tilt_preset_block);
    memory.store32(camera + kCameraFov, std::bit_cast<std::uint32_t>(view.fov)); // the game's wider one, if set, follows
}

// The disc's product code ("ULES01213") from its PARAM.SFO, which ad hoc servers use to group the players of one game.
std::string disc_product_code(const std::filesystem::path &disc_image) {
    try {
        mhf::psp::IsoImage image(disc_image);
        if (const auto entry = image.find("/PSP_GAME/PARAM.SFO")) {
            if (const auto sfo = mhf::psp::ParamSfo::parse(image.read_file(*entry, 0, entry->size))) return sfo->string("DISC_ID");
        }
    } catch (const std::exception &) {
    }
    return {};
}

// "MHForever - <the disc's own title>": the window names the game that is running. The title comes from the disc image's
// PARAM.SFO (upper-case titles are shown in title case); without a readable image the window is just "MHForever".
std::string window_title(const std::filesystem::path &disc_image) {
    std::string title;
    try {
        if (!disc_image.empty()) {
            mhf::psp::IsoImage image(disc_image);
            if (const auto entry = image.find("/PSP_GAME/PARAM.SFO")) {
                if (const auto sfo = mhf::psp::ParamSfo::parse(image.read_file(*entry, 0, entry->size))) {
                    title = sfo->string("TITLE");
                }
            }
        }
    } catch (const std::exception &) {
    }
    // The disc's title carries a trademark sign (UTF-8 "\xE2\x84\xA2" or "\xC2\xAE"): not wanted in a window title.
    for (const char *mark : {"\xE2\x84\xA2", "\xC2\xAE"}) {
        for (std::size_t at = title.find(mark); at != std::string::npos; at = title.find(mark)) title.erase(at, std::strlen(mark));
    }
    while (!title.empty() && (title.back() == ' ' || title.back() == '\n')) title.pop_back();
    // A patched disc may end its title with its own version ("... COMPLETE v1.4.0"): dropped.
    if (const auto space = title.rfind(' '); space != std::string::npos && space + 2 < title.size() &&
        (title[space + 1] == 'v' || title[space + 1] == 'V') && title[space + 2] >= '0' && title[space + 2] <= '9') {
        title.erase(space);
    }
    // The taskbar cuts long window titles: a title longer than the retail "MONSTER HUNTER FREEDOM UNITE" (FUComplete's
    // "MONSTER HUNTER FREEDOM UNITE COMPLETE") drops its "MONSTER HUNTER " prefix, as the window already says MHForever.
    constexpr std::string_view kPrefix = "MONSTER HUNTER ";
    if (title.size() > 30 && title.size() > kPrefix.size()) {
        bool prefix = true;
        for (std::size_t i = 0; i < kPrefix.size(); ++i) {
            const char c = title[i] >= 'a' && title[i] <= 'z' ? static_cast<char>(title[i] - 'a' + 'A') : title[i];
            prefix = prefix && c == kPrefix[i];
        }
        if (prefix) title.erase(0, kPrefix.size());
    }
    if (title.empty()) return "MHForever";
    bool all_upper = true;
    for (const char c : title) all_upper = all_upper && !(c >= 'a' && c <= 'z');
    if (all_upper) {
        bool word_start = true;
        for (char &c : title) {
            const bool letter = c >= 'A' && c <= 'Z';
            if (letter && !word_start) c = static_cast<char>(c - 'A' + 'a');
            word_start = c == ' ' || c == '-';
        }
    }
    return "MHForever - " + title;
}

// --extract-wiki: the game wiki's data from the player's own copy (games/mhfu/wiki, docs/17-wiki.md), written to `out`
// for the launcher. Runs before anything else starts and exits: no window, no game.
// The game's menu text in the language its menus use (the PSP's, in the European release): the tables of names the
// item and equipment sets show. Empty when it cannot be read.
std::vector<std::vector<std::string>> read_menu_text(const std::filesystem::path &iso_path, const std::string &exe_path, int language) {
    std::optional<std::uint32_t> file = region::mh_wiki_text_en;
    if (language == 2 && region::mh_wiki_text_fr) file = region::mh_wiki_text_fr;
    else if (language == 3 && region::mh_wiki_text_es) file = region::mh_wiki_text_es;
    else if (language == 4 && region::mh_wiki_text_de) file = region::mh_wiki_text_de;
    else if (language == 5 && region::mh_wiki_text_it) file = region::mh_wiki_text_it;
    if (!file) return {};
    try {
        std::ifstream in(exe_path, std::ios::binary | std::ios::ate);
        if (!in || in.tellg() <= 0 || in.tellg() > 64 * 1024 * 1024) return {};
        std::vector<std::uint8_t> exe(static_cast<std::size_t>(in.tellg()));
        in.seekg(0);
        if (!in.read(reinterpret_cast<char *>(exe.data()), static_cast<std::streamsize>(exe.size()))) return {};
        mhf::psp::IsoImage iso(iso_path);
        const auto entry = iso.find("/PSP_GAME/USRDIR/DATA.BIN");
        if (!entry) return {};
        const auto data = mhf::mhfu::DataBin::open(
            [&](std::uint64_t offset, std::size_t size) { return iso.read_file(*entry, offset, size); }, entry->size,
            mhf::mhfu::find_substitution_table_candidates(exe));
        if (!data || *file >= data->files().size() || data->files()[*file].size > 4u * 1024 * 1024) return {};
        auto tables = mhf::mhfu::wiki::parse_text(data->read(*file));
        std::fprintf(stderr, "[loadouts] the menu text: %zu tables\n", tables.size());
        return tables;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[loadouts] the menu text could not be read: %s\n", e.what());
        return {};
    }
}

int extract_wiki(const std::filesystem::path &iso_path, const std::string &exe_path, const std::filesystem::path &out) {
    namespace wiki = mhf::mhfu::wiki;
    wiki::Layout layout;
    layout.items = region::mh_wiki_items;
    layout.blade_weapons = region::mh_wiki_blade_weapons;
    layout.gun_weapons = region::mh_wiki_gun_weapons;
    layout.weapon_model_classes = region::mh_wiki_weapon_model_classes;
    layout.attack_multipliers = region::mh_wiki_attack_multipliers;
    layout.sharpness_bars = region::mh_wiki_sharpness_bars;
    layout.blade_descriptions = region::mh_wiki_blade_descriptions;
    layout.gun_descriptions = region::mh_wiki_gun_descriptions;
    layout.armor = region::mh_wiki_armor;
    layout.armor_descriptions = region::mh_wiki_armor_descriptions;
    layout.decorations = region::mh_wiki_decorations;
    layout.skill_activations = region::mh_wiki_skill_activations;
    layout.create_recipes = {region::mh_wiki_recipes_head,  region::mh_wiki_recipes_chest, region::mh_wiki_recipes_arms,
                             region::mh_wiki_recipes_waist, region::mh_wiki_recipes_legs,  region::mh_wiki_recipes_blade,
                             region::mh_wiki_recipes_gun};
    layout.decoration_recipes = region::mh_wiki_decoration_recipes;
    layout.weapon_upgrades = region::mh_wiki_weapon_upgrades;
    layout.combo_list = region::mh_wiki_combo_list;
    layout.combo_index = region::mh_wiki_combo_index;
    layout.combo_records = region::mh_wiki_combo_records;
    layout.combo_rates = region::mh_wiki_combo_rates;
    layout.item_icon_colors = region::mh_wiki_item_icon_colors;
    layout.sprites = region::mh_wiki_sprites;
    layout.weapon_class_sprites = region::mh_wiki_weapon_class_sprites;
    layout.item_icon_sprites = region::mh_wiki_item_icon_sprites;
    layout.rarity_colors = region::mh_wiki_rarity_colors;
    layout.rarity_palette = region::mh_wiki_rarity_palette;
    if (region::mh_wiki_lobby_overlay_file && region::mh_wiki_lobby_overlay_address)
        layout.lobby_overlay = wiki::Layout::Overlay{*region::mh_wiki_lobby_overlay_file, *region::mh_wiki_lobby_overlay_address};
    if (region::mh_wiki_farm_overlay_file && region::mh_wiki_farm_overlay_address)
        layout.farm_overlay = wiki::Layout::Overlay{*region::mh_wiki_farm_overlay_file, *region::mh_wiki_farm_overlay_address};
    // Each shop's stages: the village store and the Pokke Points shop have 8, the guild store 9, Granny's 5 stocks.
    for (const auto &[id, lists, count] : {std::tuple{"village", region::mh_wiki_shop_village, 8u},
                                           {"guild", region::mh_wiki_shop_guild, 9u},
                                           {"granny", region::mh_wiki_shop_granny, 5u},
                                           {"pokke_points", region::mh_wiki_shop_pokke_points, 8u}})
        if (lists) layout.shops.push_back({id, *lists, count});
    for (const auto table : {region::mh_wiki_farm_mining_1, region::mh_wiki_farm_mining_2, region::mh_wiki_farm_mining_3,
                             region::mh_wiki_farm_mining_4, region::mh_wiki_farm_mining_5, region::mh_wiki_farm_mining_6})
        if (table) layout.farm_mining.push_back(*table);
    for (const auto table : {region::mh_wiki_farm_bugs_1, region::mh_wiki_farm_bugs_2, region::mh_wiki_farm_bugs_3,
                             region::mh_wiki_farm_bugs_4, region::mh_wiki_farm_bugs_5})
        if (table) layout.farm_bugs.push_back(*table);
    layout.farm_fishing = region::mh_wiki_farm_fishing;
    layout.farm_field = region::mh_wiki_farm_field;
    // The seeds' item ids: Red, Green and Yellow Seed.
    for (const auto &[seed, table] : {std::pair{std::uint16_t{194}, region::mh_wiki_farm_seed_red},
                                      {std::uint16_t{195}, region::mh_wiki_farm_seed_green},
                                      {std::uint16_t{196}, region::mh_wiki_farm_seed_yellow}})
        if (table) layout.farm_seeds.push_back({seed, *table});
    layout.farm_trenya = region::mh_wiki_farm_trenya;
    layout.drop_rows = region::mh_wiki_drop_rows;
    layout.carve_lists = region::mh_wiki_carve_lists;
    layout.carve_list_count = region::mh_wiki_carve_list_count.value_or(0);
    layout.reward_lists = region::mh_wiki_reward_lists;
    layout.reward_list_count = region::mh_wiki_reward_list_count.value_or(0);
    layout.reward_descriptors = region::mh_wiki_reward_descriptors;
    layout.capture_draws = region::mh_wiki_capture_draws;
    layout.break_draws = region::mh_wiki_break_draws;
    for (const auto &[language, file] : {std::pair{"en", region::mh_wiki_text_en}, {"fr", region::mh_wiki_text_fr},
                                         {"de", region::mh_wiki_text_de}, {"it", region::mh_wiki_text_it},
                                         {"es", region::mh_wiki_text_es}, {"ja", region::mh_wiki_text_ja}})
        if (file) layout.texts.push_back({language, *file});
    layout.quest_files_first = region::mh_wiki_quest_files_first;
    layout.quest_files_last = region::mh_wiki_quest_files_last;
    layout.quest_data_first = region::mh_wiki_quest_data_first;
    layout.quest_data_last = region::mh_wiki_quest_data_last;
    layout.quest_key = region::mh_wiki_quest_key;
    layout.item_icon_file = region::mh_wiki_item_icon_file;
    // A quest's text blocks: a Japanese slot (unused in the Western releases), then English, German, French, Spanish
    // and Italian. The Japanese release (and FUComplete, which translates it) has the first one alone, in the menu
    // text's language.
    layout.quest_languages = {"", "en", "de", "fr", "es", "it"};
    if (region::mh_wiki_quest_one_language && !layout.texts.empty()) layout.quest_languages = {layout.texts.front().language};
    if (layout.texts.empty()) {
        std::fprintf(stderr, "[mhfu] --extract-wiki: the wiki is not mapped for this release\n");
        return 3;
    }
    try {
        std::ifstream file(exe_path, std::ios::binary | std::ios::ate);
        if (!file || file.tellg() <= 0 || file.tellg() > 64 * 1024 * 1024) throw std::runtime_error("cannot read the executable");
        std::vector<std::uint8_t> exe(static_cast<std::size_t>(file.tellg()));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char *>(exe.data()), static_cast<std::streamsize>(exe.size())))
            throw std::runtime_error("cannot read the executable");
        const auto tables = mhf::mhfu::find_substitution_table_candidates(exe);
        const wiki::ElfImage image(std::move(exe));
        mhf::psp::IsoImage iso(iso_path);
        const auto entry = iso.find("/PSP_GAME/USRDIR/DATA.BIN");
        if (!entry) throw std::runtime_error("DATA.BIN is not on the disc");
        const auto data = mhf::mhfu::DataBin::open(
            [&](std::uint64_t offset, std::size_t size) { return iso.read_file(*entry, offset, size); }, entry->size,
            tables);
        if (!data) throw std::runtime_error("DATA.BIN could not be opened");
        wiki::Input input;
        input.disc_id = disc_product_code(iso_path);
        input.encode_png = [](std::uint32_t width, std::uint32_t height, std::span<const std::uint32_t> rgba) {
            return mhf::psp::textures::encode_png(width, height, rgba.data());
        };
        input.read = [&](std::uint32_t address, std::span<std::uint8_t> bytes) { return image.read(address, bytes); };
        input.file = [&](std::uint32_t id) {
            if (id >= data->files().size() || data->files()[id].size > 16u * 1024 * 1024) return std::vector<std::uint8_t>{};
            return data->read(id);
        };
        const auto result = wiki::extract(input, layout);
        std::error_code ec;
        std::filesystem::create_directories(out.parent_path(), ec);
        auto partial = out;
        partial += ".part";
        {
            std::ofstream o(partial, std::ios::binary | std::ios::trunc);
            o.write(result.json.data(), static_cast<std::streamsize>(result.json.size()));
            o.close();
            if (!o) throw std::runtime_error("cannot write " + partial.string());
        }
        std::filesystem::rename(partial, out); // all or nothing: the launcher never reads a half-written file
        std::fprintf(stderr, "[mhfu] wiki: %s -> %s\n", result.summary.c_str(), out.string().c_str());
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[mhfu] --extract-wiki failed: %s\n", e.what());
        return 1;
    }
}


using mhf::mhfu::kMostPlayers;

// Everything the command line asks for, read once for all players. Player 1's runtime options are `options`; the other
// players' differ only where player_options() says.
struct GameSetup {
    std::optional<int> exit_code; // set when the program ends at once (a wrong command line: 2)
    mhf::psp::RuntimeOptions options;
    std::string exe;
    std::filesystem::path dump_folder;
    unsigned dump_every = 30;
    double dump_from = 0.0; // seconds of run time before frames are dumped
    double seconds = 0;
    bool window = false;
    bool auto_dialogs = false;
    bool software = false; // --software: draw with the CPU renderer even in a window
    std::string renderer = "gl"; // --renderer gl|vulkan: the GPU renderer (Vulkan is experimental, issue #216)
    int render_scale = 4;  // --scale N: internal resolution = N x 480x272 (GPU renderer)
    bool fullscreen = false;
    std::string texture_filter = "auto"; // --texture-filter auto|linear|nearest (enhancement, auto by default)
    bool smaa = false; // --smaa: SMAA 1x anti-aliasing on 3D scenes (enhancement, off by default)
    std::string start_hint, start_hint_detail; // --start-hint, --start-hint-detail: a notice once, early (Frontend)
    int target_fps = 30; // --fps N: 30 (the game's own rate) or a multiple of it up to 180
    int logic_fps = 30;  // --logic-fps 60|120: the game's own logic at that rate in villages and quests (logic_rate.hpp)
    int hud_size = 100; // --hud-size N: the quest HUD's size in percent (enhancement)
    mhf::psp::ScreenDisplay screen_display{}; // --screen-display: how much of the game's display is drawn (enhancement)
    bool widescreen = false; // --widescreen: the 3D fills a window wider than the PSP's screen (enhancement)
    // The projected shadows (enhancement): --projected-shadows turns them on, --no-whole-map-shadows leaves only the hunter and
    // monsters casting, --shadow-quality 0..2 (low by default), --shadow-darkness 0..100 (50: as each zone was tuned).
    bool projected_shadows = false, whole_map_shadows = true, ambient_occlusion = true, fire = false;
    int shadow_quality = 0, shadow_darkness = 50;
    bool true_weapon_values = false; // --true-weapon-values: menus show attack and element without display multipliers
    bool quest_return = false; // --quest-return: "Return from Quest" in the Start menu once a solo quest is done
    bool key_quests = false; // --key-quests: a label on the key quests at the quest counters
    bool fast_transitions = false; // --fast-transitions: no waiting between frames on the black and loading screens
    bool hall_chat = false; // --hall-chat: the players of a hall write to each other (T key), over the ad hoc server
    int hdr_white = 203, hdr_peak = 600, hdr_effects = 400; // --hdr-white, --hdr-peak, --hdr-effects <nits>
    bool hdr_adjust = false;           // --hdr-adjust: the menu opens at its HDR page, once
    bool hdr = false;                  // --hdr <0|1>: HDR10 where the display and its driver offer it (Vulkan)
    int rumble = 0;                    // --rumble <1-3>: the controller vibrates with the hunt, soft to strong (rumble_logic.hpp)
    int light_bar = 0;                 // --light-bar <1-2>, embers or jade: the controller's light shows the hunter's health (light_logic.hpp)
    bool smooth_music_changes = false; // --smooth-music-changes: no standing still while the old music plays out
    bool loadouts = false; // --loadouts: item sets and equipment set pages from an item box's menu (loadouts.hpp)
    // --weapon-tree, --weapon-tree-all: the smithy's Create and Improve Weapon open a weapon tree (weapon_tree.hpp)
    mhf::mhfu::WeaponTreeMode weapon_tree = mhf::mhfu::WeaponTreeMode::off;
    bool fast_supply_box = false; // --fast-supply-box: the supply box takes the next button soon after a take-out
    bool hide_download = false; // --hide-download: the game menu without DOWNLOAD
    bool fps_counter = false; // --fps-counter: frames shown per second, in the top right corner
    bool hall_felyne_meal = false;      // --hall-felyne-meal: Triangle at a hall table opens the Felyne Kitchen's meals
    bool hall_change_equipment = false; // --hall-change-equipment: the hall's Small Item Box offers Change Equipment
    // --damage-numbers and what goes with it (damage/hud.hpp)
    bool damage_numbers = false, damage_only_mine = false;
    std::optional<int> damage_style, damage_size, damage_duration, damage_spread;
    int village_draw_distance = 100; // --village-draw-distance 100-400: how far the village's people are shown
    bool smithy_browse = false; // --smithy-browse: the smithy's lists scroll with the R or Info panel open
    bool smithy_layout = false; // --smithy-layout: with Info open, Info on the left and the list with materials on the right
    bool analog_camera = false; // --analog-camera: the right stick turns and tilts the camera by how far it is pushed
    float turn_speed = 1.0f, tilt_speed = 1.0f; // --analog-camera-turn-speed, --analog-camera-tilt-speed (AnalogCamera)
    float aim_speed = 1.0f;                     // --analog-aim-speed
    bool mouse_camera = false; // --mouse-camera: the mouse turns and tilts the camera too
    float mouse_speed = 1.0f;  // --mouse-camera-speed
    bool log_overlays = true;  // --quiet-overlays: off
    bool skip_intro = false;   // --skip-intro
    bool gathering_indicators = false, gathering_tools = false, hold_to_gather = false; // mhf::mhfu::Gathering
    bool horn_songs = false; // --horn-songs: the hunting horn's songs over the quest HUD (enhancement)
    bool sharpness_gauge = false; // --sharpness-gauge: how much of the sharpness colour is left, on the blade (enhancement)
    bool monster_health = false; // --monster-health: the large monsters' health at the top of the quest HUD (enhancement)
    bool monster_health_numbers = false; // --monster-health-numbers: with the health itself next to the percentage
    std::string horn_songs_place = "next-to-sheet"; // --horn-songs-place: where (overlay/song_panel.hpp, parse_song_spot)
    mhf::host::KeyBindings keyboard; // --keymap: the launcher's keyboard bindings
    mhf::host::PadBindings controller; // --padmap: the launcher's controller bindings
    std::vector<mhf::host::ActionBindings> actions; // --actions: the advanced controls' bindings, by action
    std::string controls_file;         // --controls-file: where the in-game menu writes the bindings the player changes
    bool online_menu = false;          // --online-menu: no launcher; the in-game menu chooses the server (or Off), saved there too
    std::string texture_pack;          // --texture-pack: a texture pack's folder or ZIP file (MHF_TEXTURE_PACK too; the argument wins)
    std::vector<std::string> other_texture_packs; // --other-texture-pack, as often as there are: more of them, chosen in the menu
    std::vector<std::string> texture_pack_names;  // --texture-pack-name, once for each in the same order, the first's too: what the menu calls them
    std::string texture_pack_used;                // --use-texture-pack: the name of the one drawn at the start; else the first
    int pack_used() const {
        const auto at = std::find(texture_pack_names.begin(), texture_pack_names.end(), texture_pack_used);
        const auto n = static_cast<std::size_t>(at - texture_pack_names.begin());
        return at != texture_pack_names.end() && n <= other_texture_packs.size() ? static_cast<int>(n) : 0;
    }
    bool texture_pack_on = true;       // --texture-pack-off: the pack is there but not drawn until the menu turns it on
    bool graphics_presets = false;     // --graphics-presets: the in-game menu's looks as a whole (graphics_presets.hpp)
    bool pack_mipmaps = false;         // --pack-mipmaps: mip levels made for the pack's images that ship none
    int anisotropy = 16;               // --anisotropy N: the pack's anisotropic filtering, 1 (off) to 16
    std::string friends_file, friend_actions_file; // --friends-file, --friend-actions-file: friends in the Online tab
    std::string adhoc_nick;            // --adhoc-nick: the name other players see online (default: --name)
    std::vector<ScriptedPress> script;
    std::string wiki_out;       // --extract-wiki <file>
    bool language_pick = false; // --language was given: the game screen that confirms it is answered by one press
    int players = 1;            // --players N
    bool drop_in = false;       // --drop-in: players join and leave while playing, up to --players (default 4)
    bool players_at_once = false; // --players-at-once: every seat's game starts at once (measuring without controllers)
    // Players 2 to 4 (index 1 to 3; index 0, player 1, is unused: --memstick, --adhoc-nick, --adhoc-mac):
    // --memstick-pK, --adhoc-nick-pK, --adhoc-mac-pK, --input-pK.
    std::array<std::filesystem::path, kMostPlayers> player_memsticks;
    std::array<std::string, kMostPlayers> player_nicks;
    std::array<std::optional<std::array<std::uint8_t, 6>>, kMostPlayers> player_macs;
    std::array<std::vector<ScriptedPress>, kMostPlayers> player_scripts;
    // --profiles: where each player the host knows (host::GamepadInfo::profile) keeps their own saves (profiles.hpp).
    std::filesystem::path profiles;
};

// The command line (and the environment variables that stand in for arguments). Nothing starts: wrong arguments are
// reported and set exit_code.
GameSetup parse_args(int argc, char **argv) {
    GameSetup s;
    mhf::psp::RuntimeOptions &options = s.options;
    const auto fail = [&s](int code) {
        s.exit_code = code;
        return s;
    };
    bool players_given = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--iso" && i + 1 < argc) options.disc_image = argv[++i];
        else if (a == "--exe" && i + 1 < argc) s.exe = argv[++i];
        else if (a == "--mods" && i + 1 < argc) options.mods = argv[++i]; // the list of files the player's mods replace
        else if (a == "--memstick" && i + 1 < argc) options.memstick_root = argv[++i];
        else if (a == "--data-install-from-disc") options.data_install_from_disc = true; // enhancement, off by default
        else if (a == "--no-data-install-from-disc") options.data_install_from_disc = false; // where a host turns it on
        else if (a == "--hide-download") s.hide_download = true; // off by default
        else if (a == "--no-hide-download") s.hide_download = false; // where a host turns it on
        else if (a == "--trace") options.trace_imports = true;
        else if (a == "--quiet-overlays") s.log_overlays = false;
        else if (a == "--dump-frames" && i + 1 < argc) s.dump_folder = argv[++i];
        else if (a == "--dump-every" && i + 1 < argc) s.dump_every = static_cast<unsigned>(std::stoul(argv[++i]));
        else if (a == "--dump-from" && i + 1 < argc) s.dump_from = std::stod(argv[++i]);
        else if (a == "--seconds" && i + 1 < argc) s.seconds = std::stod(argv[++i]);
        else if (a == "--window") s.window = true;
        else if (a == "--software") s.software = true;
        else if (a == "--renderer" && i + 1 < argc) s.renderer = argv[++i];
        else if (a == "--scale" && i + 1 < argc) s.render_scale = std::clamp(std::stoi(argv[++i]), 1, 10);
        else if (a == "--fullscreen") s.fullscreen = true;
        else if (a == "--smooth-textures") s.texture_filter = "linear"; // deprecated alias for --texture-filter linear
        else if (a == "--texture-filter" && i + 1 < argc) {
            const std::string mode = argv[++i];
            if (mode == "auto" || mode == "linear" || mode == "nearest") s.texture_filter = mode;
            else std::fprintf(stderr, "[mhfu] --texture-filter: unknown mode '%s' (auto, linear, nearest), ignored\n", mode.c_str());
        }
        else if (a == "--fps-counter") s.fps_counter = true; // off by default
        else if (a == "--quest-return") s.quest_return = true; // enhancement, off by default
        else if (a == "--key-quests") s.key_quests = true; // enhancement, off by default
        else if (a == "--fast-transitions") s.fast_transitions = true; // enhancement, off by default
        else if (a == "--hall-chat") s.hall_chat = true;               // enhancement, off by default
        else if (a == "--smooth-music-changes") s.smooth_music_changes = true; // enhancement, off by default
        else if (a == "--loadouts") s.loadouts = true;                 // enhancement, off by default
        else if (a == "--weapon-tree") s.weapon_tree = mhf::mhfu::WeaponTreeMode::discovered; // enhancement, off by default
        else if (a == "--weapon-tree-all") s.weapon_tree = mhf::mhfu::WeaponTreeMode::all;    // the same, with every weapon
        else if (a == "--hall-change-equipment") s.hall_change_equipment = true; // research, off by default
        else if (a == "--hall-felyne-meal") s.hall_felyne_meal = true;           // research, off by default
        else if (a == "--damage-numbers") s.damage_numbers = true;
        else if (a == "--damage-only-mine") s.damage_only_mine = true;
        else if (a == "--damage-style" && i + 1 < argc) s.damage_style = std::clamp(std::stoi(argv[++i]), 0, 1);
        else if (a == "--damage-size" && i + 1 < argc) s.damage_size = std::clamp(std::stoi(argv[++i]), 30, 300);
        else if (a == "--damage-duration" && i + 1 < argc) s.damage_duration = std::clamp(std::stoi(argv[++i]), 400, 2000);
        else if (a == "--damage-spread" && i + 1 < argc) s.damage_spread = std::clamp(std::stoi(argv[++i]), 0, 200);
        else if (a == "--actions" && i + 1 < argc) s.actions = mhf::host::parse_action_map(argv[++i]);
        else if (a == "--smaa") s.smaa = true; // enhancement, off by default
        else if (a == "--start-hint" && i + 1 < argc) s.start_hint = argv[++i];
        else if (a == "--start-hint-detail" && i + 1 < argc) s.start_hint_detail = argv[++i];
        else if (a == "--fps" && i + 1 < argc) s.target_fps = std::clamp(std::stoi(argv[++i]), 30, 180); // enhancement
        else if (a == "--logic-fps" && i + 1 < argc) s.logic_fps = std::stoi(argv[++i]); // experimental, offline only
        else if (a == "--hud-size" && i + 1 < argc) s.hud_size = std::clamp(std::stoi(argv[++i]), 50, 100); // enhancement
        else if (a == "--screen-display" && i + 1 < argc) s.screen_display = mhf::psp::parse_screen_display(argv[++i]).value_or(mhf::psp::ScreenDisplay::all);
        else if (a == "--widescreen") s.widescreen = true; // enhancement, off by default
        else if (a == "--projected-shadows") s.projected_shadows = true; // enhancement, off by default
        else if (a == "--no-projected-shadows") s.projected_shadows = false; // after the saved settings: a test without them
        else if (a == "--no-whole-map-shadows") s.whole_map_shadows = false;
        else if (a == "--no-ambient-occlusion") s.ambient_occlusion = false; // enhancement (Vulkan)
        else if (a == "--fire" && i + 1 < argc) s.fire = std::string_view(argv[++i]) == "enhanced"; // enhancement (Vulkan), off by default
        else if (a == "--shadow-quality" && i + 1 < argc) s.shadow_quality = std::clamp(std::stoi(argv[++i]), 0, 2);
        else if (a == "--shadow-darkness" && i + 1 < argc) s.shadow_darkness = std::clamp(std::stoi(argv[++i]), 0, 100);
        else if (a == "--true-weapon-values") s.true_weapon_values = true; // enhancement, off by default
        else if (a == "--fast-supply-box") s.fast_supply_box = true; // enhancement, off by default
        else if (a == "--village-draw-distance" && i + 1 < argc)
            s.village_draw_distance = std::clamp(std::stoi(argv[++i]), 100, 400); // enhancement, in percent; 100 as on the PSP
        else if (a == "--smithy-browse") s.smithy_browse = true; // enhancement, off by default
        else if (a == "--smithy-layout") s.smithy_layout = true; // enhancement, off by default; needs --smithy-browse
        else if (a == "--analog-camera") s.analog_camera = true; // enhancement, off by default
        else if (a == "--analog-camera-turn-speed" && i + 1 < argc)
            s.turn_speed = static_cast<float>(std::clamp(std::stoi(argv[++i]), 50, 200)) / 100.0f; // in percent
        else if (a == "--analog-camera-tilt-speed" && i + 1 < argc)
            s.tilt_speed = static_cast<float>(std::clamp(std::stoi(argv[++i]), 0, 200)) / 100.0f; // in percent; 0: the D-pad only
        else if (a == "--analog-aim-speed" && i + 1 < argc)
            s.aim_speed = static_cast<float>(std::clamp(std::stoi(argv[++i]), 20, 200)) / 100.0f; // in percent
        else if (a == "--mouse-camera") s.mouse_camera = true; // enhancement, off by default; works with --analog-camera
        else if (a == "--mouse-camera-speed" && i + 1 < argc)
            s.mouse_speed = static_cast<float>(std::clamp(std::stoi(argv[++i]), 25, 300)) / 100.0f; // in percent
        else if (a == "--skip-intro") s.skip_intro = true; // enhancement, off by default
        else if (a == "--gathering-indicators") s.gathering_indicators = true;
        else if (a == "--auto-gathering-tools") s.gathering_tools = true;
        else if (a == "--hold-to-gather") s.hold_to_gather = true; // enhancement, off by default
        else if (a == "--horn-songs") s.horn_songs = true; // enhancement
        else if (a == "--sharpness-gauge") s.sharpness_gauge = true; // enhancement, off by default
        else if (a == "--monster-health") s.monster_health = true; // enhancement, off by default
        else if (a == "--monster-health-numbers") s.monster_health_numbers = true;
        else if (a == "--hdr-adjust") s.hdr_adjust = true;
        else if (a == "--hdr-white" && i + 1 < argc) s.hdr_white = std::stoi(argv[++i]);
        else if (a == "--hdr-peak" && i + 1 < argc) s.hdr_peak = std::stoi(argv[++i]);
        else if (a == "--hdr-effects" && i + 1 < argc) s.hdr_effects = std::stoi(argv[++i]);
        else if (a == "--hdr" && i + 1 < argc) s.hdr = std::string_view(argv[++i]) != "0"; // enhancement, off by default
        else if (a == "--rumble" && i + 1 < argc) s.rumble = std::clamp(std::stoi(argv[++i]), 0, 3); // enhancement, off by default
        else if (a == "--light-bar" && i + 1 < argc) s.light_bar = std::clamp(std::stoi(argv[++i]), 0, 2); // enhancement, off by default
        else if (a == "--horn-songs-place" && i + 1 < argc) s.horn_songs_place = argv[++i];
        else if (a == "--music-volume" && i + 1 < argc) options.music_volume = std::clamp(std::stoi(argv[++i]), 0, 100);
        else if (a == "--sfx-volume" && i + 1 < argc) options.sfx_volume = std::clamp(std::stoi(argv[++i]), 0, 100);
        else if (a == "--language" && i + 1 < argc) {
            // The PSP's system language, which the game reads with sceUtilityGetSystemParamInt(8). English by default.
            const std::string_view code = argv[++i];
            const auto found = std::find_if(std::begin(kLanguages), std::end(kLanguages),
                                            [code](const auto &entry) { return entry.first == code; });
            if (found == std::end(kLanguages)) {
                std::fprintf(stderr, "error: unknown --language '%.*s' (en, fr, de, es, it, jp)\n",
                             static_cast<int>(code.size()), code.data());
                return fail(2);
            }
            options.system_language = found->second;
            s.language_pick = true; // the screen that answers after the highlight is satisfied by the game itself
        }
        else if (a == "--keymap" && i + 1 < argc) s.keyboard = mhf::host::parse_keymap(argv[++i]);
        else if (a == "--padmap" && i + 1 < argc) s.controller = mhf::host::parse_padmap(argv[++i]);
        else if (a == "--controls-file" && i + 1 < argc) s.controls_file = argv[++i];
        else if (a == "--online-menu") s.online_menu = true;
        else if (a == "--texture-pack" && i + 1 < argc) s.texture_pack = argv[++i];
        else if (a == "--other-texture-pack" && i + 1 < argc) s.other_texture_packs.emplace_back(argv[++i]);
        else if (a == "--texture-pack-name" && i + 1 < argc) s.texture_pack_names.emplace_back(argv[++i]);
        else if (a == "--use-texture-pack" && i + 1 < argc) s.texture_pack_used = argv[++i];
        else if (a == "--texture-pack-off") s.texture_pack_on = false;
        else if (a == "--texture-pack-on") s.texture_pack_on = true; // after the saved settings
        else if (a == "--graphics-presets") s.graphics_presets = true; // off by default
        else if (a == "--pack-mipmaps") s.pack_mipmaps = true;
        else if (a == "--anisotropy" && i + 1 < argc) s.anisotropy = std::clamp(std::stoi(argv[++i]), 1, 16);
        else if (a == "--friends-file" && i + 1 < argc) s.friends_file = argv[++i];
        else if (a == "--friend-actions-file" && i + 1 < argc) s.friend_actions_file = argv[++i];
        else if (a == "--adhoc-server" && i + 1 < argc) options.adhoc_server = argv[++i]; // online play: an ad hoc server (PPSSPP's)
        else if (a == "--adhoc-nick" && i + 1 < argc) s.adhoc_nick = argv[++i];
        else if (a == "--adhoc-room" && i + 1 < argc) options.adhoc_room = argv[++i]; // a private room's code
        else if (a == "--adhoc-mac" && i + 1 < argc) {
            if (!mhf::psp::parse_adhoc_mac(argv[++i], options.adhoc_mac)) std::fprintf(stderr, "[mhfu] --adhoc-mac: not a MAC address, ignored\n");
        }
        else if (a == "--players" && i + 1 < argc) { s.players = std::stoi(argv[++i]); players_given = true; } // split screen (experimental)
        else if (a == "--drop-in") s.drop_in = true; // split screen as players come and go
        else if (a == "--players-at-once") s.players_at_once = true; // measuring: every seat plays at once, no join
        else if (a == "--profiles" && i + 1 < argc) s.profiles = argv[++i]; // a save folder per player
        else if (const auto pm = mhf::mhfu::option_player(a, "--memstick-p"); pm && i + 1 < argc) s.player_memsticks[*pm] = argv[++i];
        else if (const auto pn = mhf::mhfu::option_player(a, "--adhoc-nick-p"); pn && i + 1 < argc) s.player_nicks[*pn] = argv[++i];
        else if (const auto pa = mhf::mhfu::option_player(a, "--adhoc-mac-p"); pa && i + 1 < argc) {
            if (std::array<std::uint8_t, 6> mac{}; mhf::psp::parse_adhoc_mac(argv[++i], mac)) s.player_macs[*pa] = mac;
            else std::fprintf(stderr, "[mhfu] %s: not a MAC address, ignored\n", a.c_str());
        }
        else if (const auto pi = mhf::mhfu::option_player(a, "--input-p"); pi && i + 1 < argc) s.player_scripts[*pi] = parse_input_script(argv[++i]);
        else if (a == "--input" && i + 1 < argc) s.script = parse_input_script(argv[++i]);
        else if (a == "--name" && i + 1 < argc) options.osk_default_text = argv[++i]; // text typed into keyboards
        else if (a == "--font" && i + 1 < argc) options.custom_font = argv[++i]; // a font file of the player's
        else if (a == "--auto-dialogs") s.auto_dialogs = true; // system dialogs answer at once even in a window
        else if (a == "--extract-wiki" && i + 1 < argc) s.wiki_out = argv[++i]; // the wiki's data, then exit
        else {
            std::fprintf(stderr, "usage: %s --iso <image.iso> --exe <decrypted executable> [--trace] [--memstick <dir>]\n",
                         argv[0]);
            return fail(2);
        }
    }
    if (options.disc_image.empty() || s.exe.empty()) {
        std::fprintf(stderr, "error: --iso and --exe are required\n");
        return fail(2);
    }
    if (s.drop_in && !players_given) s.players = kMostPlayers; // --drop-in: --players is the most there may be
    if (s.players < 1 || s.players > kMostPlayers) {
        std::fprintf(stderr, "error: --players %d: 1 to %d\n", s.players, kMostPlayers);
        return fail(2);
    }
    if (s.players == 1) s.drop_in = false; // nobody could join: one player as always
    // Split screen: one window shared by the players' pictures, which only Vulkan's renderer composes.
    if (s.players > 1 && (!s.window || s.software || s.renderer != "vulkan")) {
        std::fprintf(stderr, "error: --players %d%s: split screen needs --window and --renderer vulkan (not --software)\n",
                     s.players, s.drop_in ? " --drop-in" : "");
        return fail(2);
    }
    if (!s.wiki_out.empty()) return s; // main extracts the wiki and ends
    if constexpr (!kTrueWeaponValuesMapped) {
        if (s.true_weapon_values) {
            std::fprintf(stderr, "[mhfu] --true-weapon-values: not mapped for this release, ignored\n");
            s.true_weapon_values = false;
        }
    }
    // In a window the player answers the system dialogs (messages, keyboard, save/load) on screen.
    options.interactive_dialogs = s.window && !s.auto_dialogs;
    if (s.texture_pack.empty()) {
        if (const char *pack = std::getenv("MHF_TEXTURE_PACK")) s.texture_pack = pack;
    }
    if (options.adhoc_server.empty()) {
        if (const char *server = std::getenv("MHF_ADHOC_SERVER")) options.adhoc_server = server; // until the launcher sets it
    }
    options.adhoc_nickname = s.adhoc_nick.empty() ? options.osk_default_text : s.adhoc_nick;
    // The halls' names start with these (docs/14-rooms-and-friends.md section 1): Freedom Unite's two modes, and the
    // Japanese release's "集会所" in Shift-JIS. Any other prefix the game uses is learnt when it joins a hall.
    options.adhoc_hall_prefixes = {"MHP2Q0", "MHP2A0", "\x8F\x57\x89\xEF\x8F\x8A"};
    options.executable = s.exe; // the mods need the table in it, and the data install
    if (options.data_install_from_disc) {
        // Only where the option's place in GameSys was checked.
        const std::string disc = kFucomplete ? std::string() : disc_product_code(options.disc_image);
        if (disc != "ULES01213" && disc != "ULUS10391") {
            std::fprintf(stderr, "[mhfu] --data-install-from-disc: not checked for this release, ignored\n");
            options.data_install_from_disc = false;
        }
    }
    return s;
}

// Split screen: what a player's game writes to stdout and stderr, a line at a time after "[pK] ", so the players'
// output can be told apart.
std::function<void(int, std::string_view)> player_console(int player) {
    struct Lines {
        std::string tag;
        std::mutex mutex;
        std::string pending[2]; // stdout's, stderr's
        ~Lines() {
            for (int i = 0; i < 2; ++i) {
                if (!pending[i].empty()) std::fprintf(i == 0 ? stdout : stderr, "%s%s\n", tag.c_str(), pending[i].c_str());
            }
        }
    };
    auto lines = std::make_shared<Lines>();
    lines->tag = "[p" + std::to_string(player + 1) + "] ";
    return [lines](int fd, std::string_view text) {
        std::lock_guard lock(lines->mutex);
        std::string &pending = lines->pending[fd == 1 ? 0 : 1];
        pending.append(text);
        for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
            std::FILE *out = fd == 1 ? stdout : stderr;
            std::fprintf(out, "%s%.*s", lines->tag.c_str(), static_cast<int>(end + 1), pending.data());
            std::fflush(out); // in its place among the other lines, also when stdout is a file
            pending.erase(0, end + 1);
        }
    };
}

// The runtime options of `player` (0 is player 1, the command line's own): each player has a save folder, an ad hoc
// nickname and MAC address of their own, the command line's (--memstick-pK, --adhoc-nick-pK, --adhoc-mac-pK) or made
// from player 1's (players.hpp). With `network` (split screen) the players' games meet on it, or each on the server
// when there is one, and each one's output is marked with its player. Reads the disc image for the ad hoc product code.
mhf::psp::RuntimeOptions player_options(const GameSetup &setup, int player,
                                        const std::shared_ptr<mhf::net::LocalNetwork> &network) {
    mhf::psp::RuntimeOptions options = setup.options;
    if (network) {
        // Split screen: the players meet on their own network, or with a server each on it as a console of their own
        // (with the PSP and PPSSPP players there).
        if (options.adhoc_server.empty()) options.adhoc_local = network;
        options.console = player_console(player);
        options.log_tag = "p" + std::to_string(player + 1);
        // Split screen: one game's background music is heard, a quest's before the village's, and what a player sets off
        // (shared_music.hpp).
        options.player = player;
    }
    if (player > 0) {
        options.memstick_root = !setup.player_memsticks[player].empty() ? setup.player_memsticks[player]
                                                                         : mhf::mhfu::player_memstick(options.memstick_root, player);
        options.adhoc_nickname = !setup.player_nicks[player].empty() ? setup.player_nicks[player]
                                                                     : mhf::mhfu::player_nickname(options.adhoc_nickname, player);
        options.adhoc_mac = setup.player_macs[player].value_or(mhf::mhfu::player_mac(options.adhoc_mac, player));
    }
    if (!options.adhoc_server.empty()) options.adhoc_product_code = disc_product_code(options.disc_image);
    return options;
}

#if defined(MHF_HAS_FRONTEND)
mhf::psp::TextureFilter texture_filter(const GameSetup &setup) {
    return mhf::psp::parse_texture_filter(setup.texture_filter).value_or(mhf::psp::TextureFilter::Auto);
}
#endif

// What the players share: the frontend (one window; split screen gives each player a part of it, player(k)) and, with
// several players, the network their games meet on. Each player's runtime is their own (run_session).
struct SharedGame {
    int players = 1;
    std::shared_ptr<mhf::net::LocalNetwork> network; // split screen only
#if defined(MHF_HAS_FRONTEND)
    std::unique_ptr<mhf::psp::Frontend> frontend = std::make_unique<mhf::psp::Frontend>();
    bool split_open = false; // open_players opened the window for several players before their games started
#endif
    std::mutex profiles_mutex;               // --profiles: players.txt, and
    std::set<std::string> profiles_playing; // the profiles whose games run now
    std::map<int, std::filesystem::path> unnamed_folders; // seats without a profile: what they play from
};

#if defined(MHF_HAS_FRONTEND)
// --profiles: player `player`'s save folder, nickname and MAC address from the controller that joined their seat, when
// the host knows whose it is (pad.profile): their own save whichever seat they take (profiles.hpp), the name they have
// on the console, a MAC address of their own. The console's save from before profiles stays the first player's. A new
// profile while others have saves picks in its part of the window: a new hunter, or a copy of another player's save.
// Returns the profile the game plays as (empty: none, `options` as player_options made them); it is released when the
// game ends (release_profile).
std::string use_profile(const GameSetup &setup, SharedGame &shared, int player, const mhf::host::GamepadInfo &pad,
                        mhf::psp::RuntimeOptions &options) {
    if (setup.profiles.empty() || pad.profile.empty()) {
        if (!setup.profiles.empty()) {
            std::lock_guard lock(shared.profiles_mutex);
            shared.unnamed_folders[player] = options.memstick_root;
        }
        if (shared.players > 1) {
            std::fprintf(stderr, "[players] seat %d joined: no profile (%s) \xE2\x86\x92 %s\n", player + 1,
                         !pad.profile.empty() ? pad.profile.c_str() : pad.name.empty() ? "no controller" : pad.name.c_str(),
                         options.memstick_root.string().c_str());
        }
        return {};
    }
    std::unique_lock lock(shared.profiles_mutex);
    // One game per save folder: a profile already playing (two guests) plays as another ("guest-2").
    std::string profile = pad.profile;
    std::string name = pad.name.empty() ? profile : pad.name;
    mhf::mhfu::ProfileSaves saves(setup.profiles, setup.options.memstick_root);
    // Nor a save that a seat whose player the host could not tell plays from.
    shared.unnamed_folders.erase(player);
    const auto in_play = [&](const std::string &who) {
        if (shared.profiles_playing.count(who) != 0) return true;
        const std::filesystem::path folder = saves.place(who, player == 0).memstick;
        return std::ranges::any_of(shared.unnamed_folders, [&](const auto &u) { return mhf::mhfu::ProfileSaves::same(u.second, folder); });
    };
    for (int n = 2; in_play(profile); ++n) {
        profile = pad.profile + "-" + std::to_string(n);
        name = (pad.name.empty() ? pad.profile : pad.name) + " " + std::to_string(n);
    }
    shared.profiles_playing.insert(profile);
    saves.remember_name(profile, name);
    mhf::mhfu::ProfileSaves::Place place = saves.place(profile, player == 0);
    bool chosen = true;
    if (!place.known && !place.legacy && !place.copy_from.empty()) {
        std::vector<std::string> choices{"New hunter"};
        for (const std::string &other : place.copy_from) {
            std::string who = other.empty() ? std::string("the first player") : saves.name_of(other);
            choices.push_back("Copy save from " + (who.empty() ? other : who));
        }
        for (std::string title = name + ": which hunter?";;) {
            lock.unlock(); // the other players join meanwhile
            const int picked = shared.frontend->player(player).choose(title, choices);
            lock.lock();
            saves.load();
            chosen = picked >= 0;
            if (picked <= 0 || mhf::mhfu::has_save(place.memstick)) break;
            std::error_code ec;
            for (int n = 1; n < 100 && std::filesystem::exists(place.memstick, ec); ++n) { // a folder without a save: out of the copy's way
                const std::filesystem::path aside = place.memstick.string() + ".unused-" + std::to_string(n);
                if (!std::filesystem::exists(aside, ec)) std::filesystem::rename(place.memstick, aside, ec);
            }
            const std::string &other = place.copy_from[static_cast<std::size_t>(picked - 1)];
            const char *whose = other.empty() ? "the first player" : other.c_str();
            if (mhf::mhfu::copy_save(saves.folder_of(other), place.memstick)) {
                std::fprintf(stderr, "[players] %s copied the save of %s\n", profile.c_str(), whose);
                break;
            }
            std::fprintf(stderr, "[players] %s: the save of %s could not be copied\n", profile.c_str(), whose);
            title = "That save could not be copied. " + name + ": which hunter?";
        }
    }
    if (!place.known && chosen) { // (the program ended before the choice: asked again the next time)
        std::error_code ec;
        std::filesystem::create_directories(place.memstick, ec);
        if (!saves.assign(profile, place.memstick)) {
            std::fprintf(stderr, "[players] %s cannot be written: %s plays from %s this time only\n", saves.list_file().string().c_str(),
                         profile.c_str(), place.memstick.string().c_str());
        }
    }
    options.memstick_root = place.memstick;
    // The name and MAC the command line gives a seat stay; the console's first player keeps the MAC it had.
    const bool named = player == 0 ? !setup.adhoc_nick.empty() : !setup.player_nicks[static_cast<std::size_t>(player)].empty();
    if (!named) options.adhoc_nickname = name;
    const bool mac_given = player == 0 ? place.legacy && options.adhoc_mac != std::array<std::uint8_t, 6>{}
                                       : setup.player_macs[static_cast<std::size_t>(player)].has_value();
    if (!mac_given) options.adhoc_mac = mhf::mhfu::profile_mac(profile);
    // Not the name: it is the player's own, and logs get attached to public bug reports.
    std::fprintf(stderr, "[players] seat %d joined: %s \xE2\x86\x92 %s\n", player + 1, profile.c_str(),
                 place.memstick.string().c_str());
    return profile;
}

void release_profile(SharedGame &shared, const std::string &profile) {
    if (profile.empty()) return;
    std::lock_guard lock(shared.profiles_mutex);
    shared.profiles_playing.erase(profile);
}
#endif

// Sets up `player`'s game as the command line asks (switches, hooks, the in-game menu's options, the host poll) and
// runs it until it ends: its exit code. With one player the window opens here, after the runtime is made, as always.
int run_session(const GameSetup &setup, SharedGame &shared, Runtime &runtime, int player) {
    static const bool auto_all = std::getenv("MHF_AUTO_ALL") != nullptr && std::atoi(std::getenv("MHF_AUTO_ALL")) != 0;
    if (player == 0 || auto_all) g_auto_rt = &runtime;
    g_live_player = player + 1;
    const mhf::psp::RuntimeOptions &options = runtime.options();
    const std::string &exe = setup.exe;
    // This game's own switches and state (Runtime::state), set from the command line; the in-game menu changes some.
    Switches &switches = runtime.state<Switches>();
    if (shared.players > 1) switches.log_tag = "[mhfu p" + std::to_string(player + 1) + "]";
    switches.log_overlays = setup.log_overlays;
    runtime.state<Intro>().skip = setup.skip_intro;
    mhf::mhfu::Gathering &gather = gathering(runtime);
    gather.indicators = setup.gathering_indicators;
    gather.automatic_tools = setup.gathering_tools;
    gather.hold_to_gather = setup.hold_to_gather;
    AnalogCamera &camera = runtime.state<AnalogCamera>();
    camera.turn_speed = setup.turn_speed;
    camera.tilt_speed = setup.tilt_speed;
    camera.aim_speed = setup.aim_speed;
    camera.mouse = setup.mouse_camera;
    camera.mouse_speed = setup.mouse_speed;
    TrueWeaponValues &weapon_values = runtime.state<TrueWeaponValues>();
    runtime.load_elf(exe);
    mhf::mhfu::attach_key_quests(runtime);
    mhf::mhfu::set_key_quests(runtime, setup.key_quests);
    mhf::mhfu::attach_quest_return(runtime);
    mhf::mhfu::set_quest_return(runtime, setup.quest_return);
    read_display_multipliers(runtime);
    weapon_values.on = setup.true_weapon_values;
#if defined(MHF_MHFU_MODULE)
    if (const auto r = mhf::mhfu::load_game_module(mhf::mhfu::game_module_path(), exe); !r) throw std::runtime_error(r.message);
#endif
    const auto programs = mhf::psp::generated::mhfu_programs();
    for (std::size_t i = 1; i < programs.size(); ++i) {
        runtime.add_overlay(*programs[i]);
    }
    // Nobody chose a nickname: the others see the hunter's name, in the chat and in the hall's list.
    if (setup.hall_chat && options.adhoc_nickname == mhf::psp::RuntimeOptions{}.osk_default_text) runtime.set_adhoc_name_source(&hunter_name);
    runtime.register_hook("mh_overlay_prepare", &on_overlay_prepare);
    runtime.register_hook("mh_save_sha1", &mhf::psp::host_sha1);
#if defined(MHF_HAS_FRONTEND)
    mhf::mhfu::damage::Hud &damage = runtime.state<mhf::mhfu::damage::Hud>();
    damage.enabled = setup.damage_numbers;
    damage.tuning.only_mine = setup.damage_only_mine ? 1 : 0;
    if (setup.damage_style) damage.tuning.style = *setup.damage_style;
    if (setup.damage_size) damage.tuning.size = *setup.damage_size;
    if (setup.damage_duration) damage.tuning.duration_ms = *setup.damage_duration;
    if (setup.damage_spread) damage.tuning.spread = *setup.damage_spread;
    if (setup.window && damage.mapped()) {
        damage.local_hunter = &local_player;
        mhf::mhfu::damage::register_hooks(runtime);
#if defined(MHF_MHFU_MODULE)
        mhf::mhfu::damage::register_module_poison_hooks(runtime);
#endif
    }
#endif
    int logic_fps = setup.logic_fps;
    if (logic_fps != 30 && !options.adhoc_server.empty()) {
        // Online, every player's game must count time alike: the higher logic rate is for playing alone.
        std::fprintf(stderr, "[mhfu] --logic-fps %d: offline only (an ad hoc server is set), the game keeps 30 fps\n", logic_fps);
        logic_fps = 30;
    }
    if (logic_fps != 30 && options.adhoc_local) {
        // Split screen: the players' games meet on the local network, so they count time alike too.
        std::fprintf(stderr, "%s --logic-fps %d: not in split screen, the game keeps 30 fps\n", switches.log_tag.c_str(), logic_fps);
        logic_fps = 30;
    }
    if (logic_fps != 30) {
        // Only where the region map has the higher rate's patches: vblanks alone would make the game run faster.
        bool mapped = false;
        for (const auto *program : programs) {
            for (const auto &patch : program->call_patches) mapped = mapped || std::string_view(patch.name) == "mh_motion_blend_counted";
        }
        if (!mapped || !mhf::mhfu::logic_rate::enable(runtime, logic_fps)) {
            std::fprintf(stderr, "[mhfu] --logic-fps %d: not offered for this release, the game keeps 30 fps\n", logic_fps);
        }
    }
    // Hooks that read a switch every time, so the in-game menu can turn their enhancement on and off.
    Transitions &transitions = runtime.state<Transitions>();
    transitions.on = setup.fast_transitions;
    mhf::psp::set_smooth_music_changes(runtime, setup.smooth_music_changes);
    if (kFastTransitionsMapped) runtime.kernel_idle_poll([rt = &runtime] { return hurry_transition(*rt); });
    switches.fast_supply_box = setup.fast_supply_box;
    switches.data_install_from_disc = options.data_install_from_disc;
    switches.hide_download = setup.hide_download;
    if (options.data_install_from_disc || setup.hide_download) {
        runtime.register_hook("mh_game_menu_opened", &on_game_menu_opened);
        runtime.register_hook("mh_game_menu_up", &on_game_menu_up);
        runtime.register_hook("mh_game_menu_down", &on_game_menu_down);
        runtime.register_hook("mh_game_menu_drawn", &on_game_menu_drawn);
    }
    switches.village_draw_distance = setup.village_draw_distance;
    runtime.register_hook("mh_supply_box_update", &on_supply_box_update);
    if (setup.hall_change_equipment && kHallEquipmentMapped) {
        for (const char *patch : kHallEquipmentPatches) runtime.enable_patch(patch);
        reserve_staging_block(runtime);
        runtime.register_hook("mh_lobby_model_memory_set", &on_lobby_model_memory_set);
        runtime.register_hook("mh_model_slots_copy", &on_model_slots_copy);
        runtime.register_hook("mh_player_fix_vram_end", &on_player_fix_vram_end);
        if constexpr (kHallAppearanceMapped) {
            runtime.set_adhoc_message_handler(&on_adhoc_message);
            runtime.register_hook("mh_lobby_peers_update", &on_lobby_peers_update);
        }
    } else if (setup.hall_change_equipment) {
        std::fprintf(stderr, "[mhfu] --hall-change-equipment: not mapped for this release, ignored\n");
    }
    if (setup.hall_felyne_meal && kHallMealMapped) {
        runtime.register_hook("mh_hall_seat_update", &on_hall_seat_update);
        runtime.register_hook("mh_hall_seat_buttons", &on_hall_seat_buttons);
        if constexpr (kHallMealGuideMapped) {
            runtime.register_hook("mh_hall_guide_stand_up", &on_hall_guide_stand_up);
            runtime.register_hook("mh_hall_guide_done", &on_hall_guide_done);
        }
    } else if (setup.hall_felyne_meal) {
        std::fprintf(stderr, "[mhfu] --hall-felyne-meal: not mapped for this release, ignored\n");
    }
    gather.language = setup.language_pick ? options.system_language
                           : kFucomplete ? 1 : disc_product_code(options.disc_image) == "ULJM05500" ? 0 : options.system_language;
    // Copied into the in-game menu's option, which may outlive this function: what it uses outlives the frontend.
    const auto load_gathering_icons = [&setup, &gather, loaded = std::make_shared<bool>(false)] {
        if (*loaded) return;
        *loaded = true; // failed loads keep the text fallback; do not retry every frame
        const char *gathering_icons = "unavailable (text fallback)";
        unsigned gathering_pack_atlases = 0;
        if (region::mh_gathering_hud_file && region::mh_gathering_items_file) {
            const std::filesystem::path &disc_image = setup.options.disc_image;
            std::unique_ptr<mhf::psp::textures::Pack> pack;
            if (const std::string &used = setup.pack_used() > 0 ? setup.other_texture_packs[static_cast<std::size_t>(setup.pack_used() - 1)] : setup.texture_pack; !used.empty()) {
                const auto game_id = disc_product_code(disc_image);
                const auto folder = mhf::psp::textures::Pack::locate(used, game_id);
                std::string error;
                pack = mhf::psp::textures::Pack::open(folder.empty() ? std::filesystem::path(used) : folder, game_id, error);
            }
            if (auto art = mhf::mhfu::load_game_gathering_art(disc_image, setup.exe,
                    *region::mh_gathering_hud_file, *region::mh_gathering_items_file, pack.get(), &gathering_pack_atlases)) {
                gather.set_icons(std::move(*art));
                gathering_icons = gathering_pack_atlases ? "selected texture pack" : "original game textures";
            }
        }
        std::fprintf(stderr, "[gathering] icons: %s (%u/2 pack atlases, originals for the rest)\n",
                     gathering_icons, gathering_pack_atlases);
    };
    if (gather.indicators || gather.automatic_tools) load_gathering_icons();
    runtime.register_hook("mh_gathering_prompt_update", &on_gathering_update);
    runtime.register_hook("mh_pad_updated", &on_pad_updated); // --hold-to-gather gives the game its presses here
    runtime.register_hook("mh_draw_wait", &on_draw_wait); // sleeps through the game's wait for its drawing
    runtime.register_hook("mh_intro_title_screen", &on_intro_title_screen); // --skip-intro's sound banks
    const bool smithy_layout = setup.smithy_layout;
    const bool smithy_browse = setup.smithy_browse || smithy_layout; // the layout scrolls the list with Info open
    if (smithy_browse && kSmithyBrowseMapped) {
        for (const char *patch : kSmithyBrowsePatches) runtime.enable_patch(patch);
        runtime.register_hook("mh_smithy_create_list_update", &on_smithy_create_list_update);
        runtime.register_hook("mh_smithy_improve_list_update", &on_smithy_improve_list_update);
        if (smithy_layout && kSmithyLayoutMapped) {
            for (const char *patch : kSmithyLayoutPatches) runtime.enable_patch(patch);
            runtime.register_hook("mh_smithy_panel_draw", &on_smithy_panel_draw);
            runtime.register_hook("mh_smithy_model_update", &on_smithy_model_update);
            runtime.state<Smithy>().layout = true;
        } else if (smithy_layout) {
            std::fprintf(stderr, "[mhfu] --smithy-layout: not mapped for this release, ignored\n");
        }
    } else if (smithy_browse) {
        std::fprintf(stderr, "[mhfu] --smithy-browse: not mapped for this release, ignored\n");
    }
    camera.on = setup.analog_camera;
    { // the region map's call patches (FUComplete's camera function runs in the interpreter, which runs them too)
        runtime.register_hook("mh_camera_aspect_made", &on_camera_aspect_made); // widescreen
        runtime.register_hook("mh_camera_aspect_reset", &on_camera_aspect_reset);
        runtime.register_hook("mh_camera_aspect_culling", &on_camera_aspect_culling);
        runtime.register_hook("mh_village_fade", &on_village_draw_distance);
        runtime.register_hook("mh_village_fade_start", &on_village_draw_distance);
        runtime.register_hook("mh_camera_buttons_copied", &on_camera_buttons_copied);
        runtime.register_hook("mh_camera_turn_buttons_test", &on_camera_turn_buttons_test);
        runtime.register_hook("mh_camera_turn_amount_chosen", &on_camera_turn_amount_chosen);
        runtime.register_hook("mh_camera_tilt_preset_chosen", &on_camera_tilt_preset_chosen);
    }
    const bool window = setup.window;
    std::function<void()> extra;
    // Player 1 has --input and --dump-frames; the others --input-pK. --seconds ends every player's game.
    const std::vector<ScriptedPress> &player_script = player == 0 ? setup.script : setup.player_scripts[player];
    const std::filesystem::path &player_dumps = player == 0 ? setup.dump_folder : std::filesystem::path{};
    if (!player_dumps.empty() || setup.seconds > 0 || !player_script.empty() || setup.language_pick) {
        // What the poll below keeps a copy of.
        const std::filesystem::path dump_folder = player_dumps;
        const unsigned dump_every = setup.dump_every;
        const double dump_from = setup.dump_from, seconds = setup.seconds;
        const std::vector<ScriptedPress> script = player_script;
        const bool language_pick = setup.language_pick;
        const std::string log_tag = switches.log_tag;
        if (!dump_folder.empty()) std::filesystem::create_directories(dump_folder);
        auto *rt = &runtime;
        std::uint64_t last_vblank = 0;
        unsigned frame = 0;
        // The boot's language screen is the first screen that waits for input. When the player picked a language
        // with --language (the launcher shortcut already selects it), the game highlights that language, so one
        // confirm press satisfies the screen and the boot goes on without a language step.
        //
        // Sending the press blind (a fixed time after the boot) races the player's first seconds: on a slow boot
        // it could land before the screen, on a fast one long after. Instead the press waits for the screen: the
        // boot's scene counter (a data symbol of the region, see kLanguageScreenStageAddress) steps through its
        // start-up screens and holds a known value while the language screen waits, verified against dumps of the
        // whole guest RAM paired with the dumped display.
        // The language is preselected by the runtime's answer either way; the press only happens where the
        // region's symbol map names that counter.
        // The marker fires while the screen is still fading in and ignoring input, so the cross is pulsed (press
        // and release, each ~150 ms) until the screen answers and the stage moves on. A fresh press is what the
        // screen reads; a cross merely held since the fade-in never counts. The sequence is capped and sent once.
        constexpr std::uint64_t kLanguagePressMaxUs = 6000000;
        constexpr std::uint64_t kLanguagePulseUs = 9 * mhf::psp::kVblankPeriodUs;
        bool language_screen_handled = false;
        std::uint64_t language_press_deadline = 0;
        extra = [=]() mutable {
            const std::uint64_t now = rt->now_us();
            if (seconds > 0 && static_cast<double>(now) > seconds * 1e6) {
                std::fprintf(stderr, "%s time limit reached\n", log_tag.c_str());
                rt->dump_threads();
                rt->exit_program_from_host(0);
            }
            const std::uint32_t stage =
                kLanguageScreenStageAddress ? rt->memory().load32(*kLanguageScreenStageAddress) : 0u;
            const bool language_screen_up =
                kLanguageScreenStageAddress.has_value() && stage == kLanguageScreenStageValue;
            if (language_pick && !language_screen_handled && language_screen_up) {
                language_screen_handled = true; // one press sequence: the screen answers and the boot continues
                language_press_deadline = now + kLanguagePressMaxUs;
            }
            const bool answering_language_screen =
                language_pick && language_screen_handled && language_screen_up && now < language_press_deadline;
            const bool press_language = answering_language_screen && (now / kLanguagePulseUs) % 2 == 0;
            // The pad state is refreshed on every poll while answering, including the released half: leaving it
            // untouched would keep the cross latched and the screen would never see a fresh press. Only while
            // answering, though: the frontend sets the player's own input on the same poll before this runs, so
            // writing here afterwards would throw it away and leave the controls dead.
            if (!script.empty() || answering_language_screen) {
                mhf::psp::ControllerState pad;
                std::uint32_t right_stick = 0;
                for (const auto &p : script) {
                    const double t = static_cast<double>(now) / 1e6;
                    double at_s = p.at_seconds;
                    if (at_s >= 1000) {
                        if (g_goto_done_at < 0) continue;
                        at_s = g_goto_done_at + (at_s - 1000);
                    } else if (g_goto_done_at >= 0 && at_s >= g_goto_done_at) {
                        continue; // the boot's presses end once the hunter has arrived
                    }
                    if (t < at_s || t >= at_s + p.duration) continue;
                    pad.buttons |= p.buttons;
                    if (p.right_x != 0.0f || p.right_y != 0.0f) right_stick |= p.buttons; // not the d-pad itself
                    if (p.stick_x != 0) pad.lx = static_cast<std::uint8_t>(128 + p.stick_x);
                    if (p.stick_y != 0) pad.ly = static_cast<std::uint8_t>(128 + p.stick_y);
                    if (p.right_x != 0.0f) pad.right_stick_x = p.right_x;
                    if (p.right_y != 0.0f) pad.right_stick_y = p.right_y;
                }
                if (g_abandon_at >= 0) {
                    const double t = static_cast<double>(now) / 1e6 - g_abandon_at;
                    // The save question comes after the retiring and a loading, its time not known: from 10 s on,
                    // right (to no) and confirm every 3 s until the village (or the next try).
                    if (t >= 10) {
                        const double u = std::fmod(t - 10, 3.0);
                        if (u >= 0.5 && u < 0.6) pad.buttons |= mhf::psp::buttons::kRight;
                        if (u >= 1.5 && u < 1.65) pad.buttons |= mhf::psp::buttons::kCross;
                    }
                    for (const auto &p : g_abandon_presses) {
                        if (t >= p.at_seconds && t < p.at_seconds + p.duration) pad.buttons |= p.buttons;
                    }
                }
                if (g_auto_cross) pad.buttons |= mhf::psp::buttons::kCross;
                pad.buttons |= g_auto_buttons;
                if (g_auto_lx != 0 || g_auto_ly != 0) {
                    pad.lx = static_cast<std::uint8_t>(128 + g_auto_lx);
                    pad.ly = static_cast<std::uint8_t>(128 + g_auto_ly);
                }
                if (press_language) pad.buttons |= mhf::psp::buttons::kCross;
                if (mhf::mhfu::look_level() > 0) right_stick |= rt->state<mhf::mhfu::LookDriver>().hold(pad);
                pad.dpad_buttons = pad.buttons & ~right_stick & (mhf::psp::buttons::kUp | mhf::psp::buttons::kDown |
                                                  mhf::psp::buttons::kLeft | mhf::psp::buttons::kRight);
                mhf::psp::set_controller_state(*rt, pad);
            }
            // One dump per `dump_every` vblanks, even when the host is not polled on that exact vblank.
            const std::uint64_t slot = now / mhf::psp::kVblankPeriodUs / dump_every;
            if (dump_folder.empty() || slot == last_vblank || static_cast<double>(now) < dump_from * 1e6) return;
            last_vblank = slot;
            char name[32];
            std::snprintf(name, sizeof name, "frame_%06u.png", ++frame);
            mhf::psp::dump_display(*rt, dump_folder / name);
        };
    }
    // In a window the in-game menu can turn true weapon values on later, so they are looked after on every poll.
    if (setup.true_weapon_values || (window && kTrueWeaponValuesMapped && !kFucomplete)) {
        // Headless runs then always have a host poll, so the kernel no longer reports a deadlock (kernel.cpp).
        extra = [rt = &runtime, previous = std::move(extra)]() {
            show_true_weapon_values(*rt);
            if (previous) previous();
        };
    }
    // RetroAchievements' notices (casual mode, when the launcher signed the player in): over the game in a window, in
    // the log otherwise. One account, so the first player's game only.
    std::function<void(mhf::achievements::Notice)> achievement_notice = mhf::psp::achievement_log_notices();
#if defined(MHF_HAS_FRONTEND)
    // Where the game meets the frontend: everything below goes through `frontend`, this player's side of it. Split
    // screen opened the window before the players' games started (run_game); one player opens it here.
    mhf::psp::Frontend &frontend = shared.frontend->player(player);
    bool shown = shared.split_open;
    if (!shown) {
        frontend.set_hdr(setup.hdr);
        frontend.set_hdr_levels(setup.hdr_white, setup.hdr_peak, setup.hdr_effects);
        if (setup.hdr_adjust) frontend.set_hdr_adjust();
        if (!frontend.set_renderer(setup.renderer)) {
            std::fprintf(stderr, "[mhfu] --renderer %s: not a renderer (gl, vulkan)\n", setup.renderer.c_str());
            return 2;
        }
        shown = window && frontend.open(window_title(options.disc_image).c_str(), false, 2, !setup.software, setup.render_scale,
                                        setup.fullscreen, texture_filter(setup), setup.target_fps, setup.keyboard, setup.controller);
    }
    if (shown) {
        // The launcher's files are player 1's: another player's changes to the bindings last for the session.
        if (player == 0) {
            frontend.set_controls_file(setup.controls_file);
            frontend.set_friends_files(setup.friends_file, setup.friend_actions_file);
            frontend.set_online_choice(setup.online_menu);
            achievement_notice = mhf::psp::achievement_window_notices(frontend);
            if (!setup.actions.empty()) { // the keyboard, the mouse and the advanced controls are the first player's
                frontend.set_actions("mhfu", setup.actions, [rt = &runtime] { return mhf::mhfu::action_state(*rt); });
            }
        }
        if (!setup.texture_pack.empty()) {
            frontend.set_texture_pack(setup.texture_pack, disc_product_code(options.disc_image), setup.pack_mipmaps, setup.anisotropy);
            if (!setup.other_texture_packs.empty() || mhf::psp::textures::making() != nullptr) // the menu names them
                frontend.set_other_texture_packs(setup.other_texture_packs, setup.texture_pack_names, setup.pack_used());
        }
        frontend.set_texture_pack_on(setup.texture_pack_on);
        // Not with the game's logic at another rate, which has no in-between pictures: the frame rate is not the menu's then.
        if (setup.graphics_presets && setup.logic_fps == 30) frontend.offer_graphics_presets(mhf::mhfu::graphics_presets(), setup.render_scale);
        frontend.set_shadow_textures({std::begin(kShadowAirTextures), std::end(kShadowAirTextures)},
                                     {std::begin(kShadowSolidTextures), std::end(kShadowSolidTextures)},
                                     {}); // caves go by the zones below
        frontend.set_shadow_cave_zones({std::begin(kShadowCaveZones), std::end(kShadowCaveZones)});
        frontend.set_shadow_haze_textures({std::begin(kShadowHazeTextures), std::end(kShadowHazeTextures)});
        frontend.set_shadow_zone_suns(shadow_zone_suns());
        frontend.set_shadow_zones({std::begin(kShadowZoneNames), std::end(kShadowZoneNames)}, shadow_zone_textures());
        frontend.set_backdrops({std::begin(mhf::mhfu::kWideBackdrops), std::end(mhf::mhfu::kWideBackdrops)});
        frontend.set_hud(setup.hud_size);
        frontend.set_screen_display(setup.screen_display);
        frontend.set_display_signs({std::begin(kDisplaySignTextures), std::end(kDisplaySignTextures)});
        frontend.set_widescreen(setup.widescreen);
        frontend.set_smaa(setup.smaa);
        frontend.set_fps_counter(setup.fps_counter);
        frontend.set_start_hint(setup.start_hint, setup.start_hint_detail);
        const char *shadow_env = std::getenv("MHF_SHADOW"); // MHF_SHADOW=1 turns them on as --projected-shadows does
        frontend.set_shadows(setup.projected_shadows || (shadow_env != nullptr && shadow_env[0] != '0'), setup.whole_map_shadows,
                             setup.shadow_quality, setup.shadow_darkness, setup.ambient_occlusion);
        frontend.set_fire(setup.fire);
        // The horn's songs over the quest HUD, read from the game a few times a second (horn_songs.hpp). The
        // in-game menu turns them on and off, so they are read even while off.
        gather.input_blocked = [&frontend] { return frontend.game_input_blocked(); };
        frontend.set_guide(mhf::mhfu::guide_pages()); // the in-game menu's Guide: controls and combos per weapon
        frontend.offer_songs(setup.horn_songs, mhf::overlay::parse_song_spot(setup.horn_songs_place).value_or(mhf::overlay::SongSpot{}));
        // The sharpness gauge (sharpness_gauge.hpp), read with them; the in-game menu turns it on and off.
        switches.sharpness_gauge = setup.sharpness_gauge;
        // The large monsters' health (monster_health.hpp) too; their names from the menu text of the language the game
        // runs in, read from the disc the first time it is on.
        switches.monster_health = setup.monster_health;
        switches.monster_health_numbers = setup.monster_health_numbers;
        auto monster_names = [iso = setup.options.disc_image, exe = std::filesystem::path(setup.exe), language = gather.language] {
            // By the PSP's system language (gathering.hpp): Japanese, English, French, Spanish, German, Italian.
            constexpr std::optional<std::uint32_t> kTexts[] = {region::mh_wiki_text_ja, region::mh_wiki_text_en,
                                                               region::mh_wiki_text_fr, region::mh_wiki_text_es,
                                                               region::mh_wiki_text_de, region::mh_wiki_text_it};
            // The reference language: the first the wiki lists (extract_wiki).
            std::optional<std::uint32_t> reference;
            for (const auto text : {region::mh_wiki_text_en, region::mh_wiki_text_fr, region::mh_wiki_text_de,
                                    region::mh_wiki_text_it, region::mh_wiki_text_es, region::mh_wiki_text_ja})
                if (!reference) reference = text;
            const std::optional<std::uint32_t> wanted =
                language >= 0 && language < 6 && kTexts[static_cast<std::size_t>(language)] ? kTexts[static_cast<std::size_t>(language)] : reference;
            if (!reference || !wanted) return std::vector<std::string>{};
            auto names = mhf::mhfu::load_monster_names(iso, exe, *reference, *wanted);
            std::fprintf(stderr, "[mhfu] monster health: %s\n", names.empty() ? "names not read, generic ones shown" : "names read");
            return names;
        };
        if (damage.mapped()) {
            for (auto &option : damage.options()) frontend.add_enhancement("Hunting", std::move(option));
        }
        extra = [&frontend, &switches, &gather, &damage, rt = &runtime, songs = mhf::mhfu::HornSongs{}, rumble = mhf::mhfu::RumbleLogic{}, light = mhf::mhfu::LightLogic{}, alone = shared.players == 1, read_at = std::uint64_t{0}, guide_reads = std::uint32_t{0},
                 monsters = std::make_shared<mhf::mhfu::MonsterHealthReader>(std::move(monster_names)),
                 previous = std::move(extra)]() mutable {
            const std::uint64_t now = rt->now_us();
            const bool refresh = now < read_at || now - read_at >= 50'000;
            if (refresh) {
                read_at = now;
                frontend.set_song_panel(songs.read(*rt));
                if (++guide_reads % 10 == 1) frontend.set_guide_now(mhf::mhfu::guide_now(*rt)); // twice a second is plenty
                frontend.set_sharpness(switches.sharpness_gauge ? mhf::shared::sharpness_left(*rt, sharpness_layout()) : std::nullopt);
                frontend.set_monster_health(switches.monster_health ? monsters->read(*rt, switches.monster_health_numbers)
                                                                    : std::nullopt);
                auto sprites = gather.sprites(*rt);
                auto text = sprites.empty() ? gather.hint(*rt) : std::string{};
                damage.set_hints(std::move(text), std::move(sprites));
            }
            if (refresh || damage.due(now)) damage.refresh(frontend, *rt, now);
            const std::uint32_t hunter = damage.feel && damage.visible(*rt) && !frontend.game_input_blocked() ? local_player(rt->memory()) : 0;
            if (hunter == 0) {
                rumble.reset();
            } else {
                const auto &m = rt->memory();
                const auto s16 = [&](std::uint32_t at) { return static_cast<int>(static_cast<std::int16_t>(m.load16(hunter + at))); };
                const mhf::mhfu::RumbleView view{s16(kObjectHealth), s16(kObjectHealthMost), m.load8(hunter + 0x298), m.load8(hunter + 0x299),
                                                   static_cast<double>(now) / 1e6};
                static const bool log = std::getenv("MHF_RUMBLE_LOG") != nullptr;
                if (log) trace_monster_actions(*rt, hunter), trace_hunter_action(*rt, hunter);
                repeat_monster_move(*rt);
                // The test bot's fights are not to shake a controller lying about.
                static const bool bot = std::getenv("MHF_FIGHT") != nullptr && !log;
                if (const auto pulse = rumble.next(view, bot ? 0.0f : mhf::mhfu::rumble_strength(switches.rumble))) {
                    if (log) std::fprintf(stderr, "%s [rumble] %.2f %.2f %d ms: health %d/%d, action %u/%u\n", switches.log_tag.c_str(),
                                          pulse->low, pulse->high, pulse->ms, view.health, view.health_most, view.group, view.step);
                    frontend.rumble(pulse->low, pulse->high, pulse->ms);
                }
            }
            {
                using mhf::mhfu::LightPlace;
                mhf::mhfu::LightView view;
                if (switches.light_bar != 0 && damage.in_quest(*rt)) {
                    const auto &m = rt->memory();
                    const std::uint32_t own = local_player(m);
                    view.place = own != 0 ? LightPlace::Quest : LightPlace::Paused;
                    if (own != 0) view.health = static_cast<std::int16_t>(m.load16(own + kObjectHealth)), view.health_most = static_cast<std::int16_t>(m.load16(own + kObjectHealthMost));
                }
                if (const auto colour = light.next(view, static_cast<mhf::mhfu::LightStyle>(switches.light_bar.load()), alone, static_cast<double>(now) / 1e6)) {
                    static const bool log = std::getenv("MHF_LIGHT_LOG") != nullptr;
                    if (log) std::fprintf(stderr, "%s [light] %.2f s %06X health %d/%d\n", switches.log_tag.c_str(), static_cast<double>(now) / 1e6,
                                          static_cast<unsigned>(*colour) & 0xFFFFFFu, view.health, view.health_most);
                    frontend.light(*colour);
                }
            }
            if (previous) previous();
        };
        if (region::mh_gathering_probe && region::mh_gathering_interact) {
            frontend.add_enhancement("Hunting", {"gatheringAssistance", "Gathering assistance",
                "Shows nearby targets; Circle selects a usable pickaxe or bug net.",
                false, gather.indicators && gather.automatic_tools ? 1 : 0, 0, 1, 1, "",
                [load_gathering_icons, &gather](int v) {
                    if (v != 0) load_gathering_icons();
                    gather.indicators = gather.automatic_tools = v != 0;
                }});
        }
        if (region::mh_gathering_probe && region::mh_gathering_interact && region::mh_pad_pressed) {
            mhf::shared::offer_hold_to_gather(frontend, gather.hold_to_gather);
        }
        if (damage.mapped()) {
            switches.rumble = setup.rumble;
            damage.feel = setup.rumble > 0;
            frontend.add_enhancement("Hunting", {"rumble", "Vibration",
                                      "The controller vibrates when a hard hit lands on you or throws you off your feet.", false,
                                      setup.rumble, 0, 3, 1, "",
                                      [&switches, &damage](int v) { switches.rumble = v, damage.feel = v > 0; },
                                      {{0, "Off"}, {1, "Soft"}, {2, "Normal"}, {3, "Strong"}}});
            switches.light_bar = setup.light_bar;
            frontend.add_enhancement("Hunting", {"lightBar", "Light bar", "In a quest the controller's light shows your health: a camp fire that burns down, or green to red.", false,
                                      setup.light_bar, 0, 2, 1, "", [&switches](int v) { switches.light_bar = v; },
                                      {{0, "Off"}, {1, "Embers"}, {2, "Green to red"}}});
        }
        // Read at the start only: the switch is kept for the next one (without a launcher, as on the PS5, the only place to set it).
        frontend.add_enhancement("Faster start", {"skipIntro", "Skip intro", "Starts at the title screen, without the logos and the opening movie. From the next start.",
                                  false, setup.skip_intro ? 1 : 0, 0, 1, 1, "", [](int) {}});
        // The enhancements the in-game menu changes while playing; the launcher keeps what is chosen there.
        const auto percent = [](float speed) { return static_cast<int>(std::lround(speed * 100.0f)); };
        if (kTrueWeaponValuesMapped && !kFucomplete) {
            frontend.add_enhancement("Smithy", {"trueWeaponValues", "Show true weapon values",
                                      "Displays attack and element without the game's display multipliers.", false,
                                      weapon_values.on ? 1 : 0, 0, 1, 1, "",
                                      [&weapon_values](int v) { weapon_values.on = v != 0; }});
        }
        if (sharpness_layout().mapped()) mhf::shared::offer_sharpness_gauge(frontend, switches.sharpness_gauge);
        if (mhf::mhfu::MonsterHealthReader::mapped()) {
            frontend.add_enhancement("Hunting", {"monsterHealth", "Monster health",
                                      "Shows the health left of each large monster in your zone, at the top of the screen.",
                                      false, switches.monster_health ? 1 : 0, 0, 1, 1, "",
                                      [&switches](int v) { switches.monster_health = v != 0; }});
            frontend.add_enhancement("Hunting", {"monsterHealthNumbers", "Monster health numbers",
                                      "Also shows the health itself next to the percentage.", false,
                                      switches.monster_health_numbers ? 1 : 0, 0, 1, 1, "monsterHealth",
                                      [&switches](int v) { switches.monster_health_numbers = v != 0; }});
        }
        if (mhf::mhfu::weapon_tree_mapped()) {
            mhf::mhfu::attach_weapon_tree(runtime, options.memstick_root / "MHForever" / "weapon-tree",
                                          [&weapon_values] { return weapon_values.on.load(); }, setup.weapon_tree);
            frontend.add_enhancement("Smithy", {"weaponTree", "Weapon tree",
                                      "Create Weapon shows a class's weapons as a tree; Improve Weapon, what one weapon comes from and improves into.",
                                      false, static_cast<int>(setup.weapon_tree), 0, 2, 1, "",
                                      [rt = &runtime](int v) { mhf::mhfu::set_weapon_tree(*rt, static_cast<mhf::mhfu::WeaponTreeMode>(v)); },
                                      {{0, "Off"}, {1, "Discovered only"}, {2, "Show all"}}});
        }
        if (mhf::mhfu::loadouts_mapped()) {
            // The names the sets show come from the game's menu text in DATA.BIN, read when first needed.
            mhf::mhfu::attach_loadouts(runtime, options.memstick_root / "MHForever" / "loadouts", disc_product_code(options.disc_image),
                [iso_path = options.disc_image, exe_path = exe, language = options.system_language]() {
                    return read_menu_text(iso_path, exe_path, language);
                }, setup.loadouts);
            frontend.add_enhancement("Village and hall", {"loadouts", "Item and equipment sets",
                                      "SELECT in an item box's menu: item sets for the pouch, names and five pages for the equipment sets.",
                                      false, setup.loadouts ? 1 : 0, 0, 1, 1, "",
                                      [rt = &runtime](int v) { mhf::mhfu::set_loadouts(*rt, v != 0); }});
        }
        if (kFastTransitionsMapped) {
            frontend.add_enhancement("Faster start", {"fastTransitions", "Fast transitions",
                                      "Shortens the black and loading screens in the village, the farm, the offline hall and solo quests.",
                                      false, transitions.on ? 1 : 0, 0, 1, 1, "",
                                      [&transitions](int v) { transitions.on = v != 0; }});
        }
        frontend.add_enhancement("Hunting", {"smoothMusicChanges", "Smooth music changes",
                                  "Keeps the pictures even when the music changes, as at the start of a fight.",
                                  false, setup.smooth_music_changes ? 1 : 0, 0, 1, 1, "",
                                  [rt = &runtime](int v) { mhf::psp::set_smooth_music_changes(*rt, v != 0); }});
        if (mhf::mhfu::kQuestReturnMapped) {
            frontend.add_enhancement("Village and hall", {"questReturn", "Return from Quest",
                                      "Once a solo quest is done, the Start menu's last entry goes to the rewards without the wait.",
                                      false, setup.quest_return ? 1 : 0, 0, 1, 1, "",
                                      [rt = &runtime](int v) { mhf::mhfu::set_quest_return(*rt, v != 0); }});
        }
        if (mhf::mhfu::kKeyQuestsMapped) {
            frontend.add_enhancement("Village and hall", {"keyQuests", "Key quest labels",
                                      "The quest counters mark the key quests on their cards.",
                                      false, setup.key_quests ? 1 : 0, 0, 1, 1, "",
                                      [rt = &runtime](int v) { mhf::mhfu::set_key_quests(*rt, v != 0); }});
        }
        if (!options.adhoc_server.empty()) {
            mhf::shared::offer_hall_chat(frontend, setup.hall_chat);
        }
        frontend.add_enhancement("Faster start", {"fastSupplyBox", "Fast supply box",
                                  "Shortens the delay between items taken from the supply box.",
                                  false, switches.fast_supply_box ? 1 : 0, 0, 1, 1, "",
                                  [&switches](int v) { switches.fast_supply_box = v != 0; }});
        frontend.add_enhancement("Village and hall", {"villageDrawDistance", "Village draw distance",
                                  "How far away the people of the village and the hall are shown. 100% is the original distance.",
                                  true, switches.village_draw_distance.load(), 100, 400, 50, "",
                                  [&switches](int v) { switches.village_draw_distance = v; }});
        {
            frontend.add_game_option({"analogCamera", "Analog camera",
                                      "The right stick moves the camera and the aim of ranged weapons in proportion to how far it is pushed.",
                                      false, camera.on ? 1 : 0, 0, 1, 1, "",
                                      [&camera](int v) { camera.on = v != 0; }});
            frontend.add_game_option({"analogCameraTurnSpeed", "Camera turn speed", "100% matches the D-pad.", true,
                                      percent(camera.turn_speed), 50, 200, 10, "analogCamera",
                                      [&camera](int v) { camera.turn_speed = static_cast<float>(v) / 100.0f; }});
            frontend.add_game_option({"analogCameraTiltSpeed", "Camera tilt speed",
                                      "Tilt speed at full stick deflection. 0% leaves the tilt to the D-pad.",
                                      true, percent(camera.tilt_speed), 0, 200, 10, "analogCamera",
                                      [&camera](int v) { camera.tilt_speed = static_cast<float>(v) / 100.0f; }});
            frontend.add_game_option({"analogAimSpeed", "Aim speed", "Aiming speed at full stick deflection. 100% matches the D-pad.",
                                      true, percent(camera.aim_speed), 20, 200, 10, "analogCamera",
                                      [&camera](int v) { camera.aim_speed = static_cast<float>(v) / 100.0f; }});
#if defined(__ANDROID__) // a finger's drag arrives as the mouse's motion (platforms/android/touch_pad.cpp)
            constexpr const char *kDragCamera = "Touch camera", *kDragSpeed = "Touch sensitivity";
            constexpr const char *kDragCameraDetail = "Dragging on the right side controls the camera and bow and bowgun aiming.";
            constexpr const char *kDragSpeedDetail = "Camera sensitivity to dragging.";
#else
            constexpr const char *kDragCamera = "Mouse camera", *kDragSpeed = "Mouse sensitivity";
            constexpr const char *kDragCameraDetail = "The mouse controls the camera and bow and bowgun aiming. Press Esc to release the mouse.";
            constexpr const char *kDragSpeedDetail = "Camera sensitivity to mouse movement.";
#endif
            frontend.add_game_option({"mouseCamera", kDragCamera, kDragCameraDetail, false,
                                      camera.mouse ? 1 : 0, 0, 1, 1, "analogCamera",
                                      [&camera](int v) { camera.mouse = v != 0; }});
            frontend.add_game_option({"mouseCameraSpeed", kDragSpeed, kDragSpeedDetail,
                                      true, percent(camera.mouse_speed), 25, 300, 25, "mouseCamera",
                                      [&camera](int v) { camera.mouse_speed = static_cast<float>(v) / 100.0f; }});
            // The mouse is held in the window while it moves the camera: both switches on.
            frontend.set_mouse_look([&camera] { return camera.on.load() && camera.mouse.load(); });
        }
        // Widescreen: the shape the frontend works out from the window reaches the game's camera at every poll.
        extra = [rt = &runtime, fe = &frontend, previous = std::move(extra)]() {
            fe->set_widest(widest_here(*rt));
            if (const int d = g_live_display; d >= 0) fe->set_screen_display(static_cast<mhf::psp::ScreenDisplay>(d));
            keep_camera_aspect(*rt, fe->game_aspect());
            if (previous) previous();
        };
        frontend.attach(runtime, extra);
    } else if (window) {
        // A player asked for a window: never keep running invisibly.
        std::fprintf(stderr, "error: the game window could not be opened (see the messages above)\n");
        return 3;
    } else if (extra) {
        runtime.kernel_host_poll(extra);
    }
#else
    // Only the windowed frontend maps the keyboard and the controller, draws the songs and the gauge.
    (void)shared;
    (void)player;
    if (window) std::fprintf(stderr, "[mhfu] built without the SDL frontend; running headless\n");
    if (extra) runtime.kernel_host_poll(extra);
#endif
    std::unique_ptr<mhf::achievements::Session> achievements;
    if (player == 0) achievements = mhf::psp::start_achievements(runtime, options.disc_image, achievement_notice);
    return runtime.run(*programs[0], "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN");
}

// The game for every player: one alone as always, or split screen (--players 2-4), each player's runtime made, run and
// gone on a thread of its own (Frontend::run_players) while this thread runs the window, the controllers and the
// sound. When the window cannot be split, player 1 plays alone. Player 1's exit code.
int run_game(const GameSetup &setup) {
    SharedGame shared;
#if defined(MHF_HAS_FRONTEND)
    if (setup.players > 1) {
        mhf::psp::Frontend &frontend = *shared.frontend;
        const std::string title = window_title(setup.options.disc_image);
        frontend.set_hdr(setup.hdr);
        frontend.set_hdr_levels(setup.hdr_white, setup.hdr_peak, setup.hdr_effects);
        if (setup.hdr_adjust) frontend.set_hdr_adjust();
        const bool opened =
            frontend.set_renderer(setup.renderer) &&
            (setup.drop_in ? frontend.open_drop_in(setup.players, title.c_str(), false, 2, setup.render_scale, setup.fullscreen,
                                                   texture_filter(setup), setup.target_fps, setup.keyboard, setup.controller)
                           : frontend.open_players(setup.players, title.c_str(), false, 2, setup.render_scale, setup.fullscreen,
                                                   texture_filter(setup), setup.target_fps, setup.keyboard, setup.controller));
        if (opened) {
            shared.players = frontend.players();
            shared.split_open = true;
            shared.network = std::make_shared<mhf::net::LocalNetwork>();
            std::fprintf(stderr, "[mhfu] split screen: the players meet %s%s\n", setup.options.adhoc_server.empty() ? "on their own network" : "on the ad hoc server ",
                         setup.options.adhoc_server.c_str());
            std::fprintf(stderr, "[mhfu] split screen: %s%d players\n", setup.drop_in ? "up to " : "", shared.players);
        } else {
            std::fprintf(stderr, "[mhfu] --players %d: split screen could not start, player 1 plays alone\n", setup.players);
            shared.frontend.reset(); // a frontend of its own for one player, nothing left of the attempt
            shared.frontend = std::make_unique<mhf::psp::Frontend>();
        }
    }
    // Player 1's game at once, every other player's once a controller joins their seat (one player: on this thread).
    return shared.frontend->run_players([&setup, &shared](int k, const mhf::host::GamepadInfo &pad) {
        // An error ends this player's game here, its runtime gone, so the frontend never finds it after.
        std::string profile;
        int code = 1;
        try {
            mhf::psp::RuntimeOptions options = player_options(setup, k, shared.network);
            profile = use_profile(setup, shared, k, pad, options);
            Runtime runtime{std::move(options)};
            code = run_session(setup, shared, runtime, k);
        } catch (const std::exception &e) {
            std::fprintf(stderr, "error: %s%s\n", shared.players > 1 ? ("player " + std::to_string(k + 1) + ": ").c_str() : "",
                         e.what());
        }
        release_profile(shared, profile);
        return code;
    }, setup.players_at_once);
#else
    Runtime runtime{player_options(setup, 0, shared.network)};
    return run_session(setup, shared, runtime, 0);
#endif
}

} // namespace

int main(int argc, char **argv) {
    const GameSetup setup = parse_args(argc, argv);
    if (setup.exit_code) return *setup.exit_code;
#if defined(MHF_REGION_DISCS)
    // A program for several releases: the disc image says which one. Nothing before this line reads region data.
    if (const std::string disc = disc_product_code(setup.options.disc_image); !region::choose_disc(disc)) {
        std::string discs;
        for (const std::string_view d : region::kDiscs) discs += (discs.empty() ? "" : ", ") + std::string(d);
        std::fprintf(stderr, "error: this program plays %s, the disc image is %s\n", discs.c_str(),
                     disc.empty() ? "missing or not readable" : disc.c_str());
        return 1;
    }
#endif
    if (!setup.wiki_out.empty()) return extract_wiki(setup.options.disc_image, setup.exe, mhf::psp::textures::from_utf8(setup.wiki_out));
    try {
        return run_game(setup);
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
