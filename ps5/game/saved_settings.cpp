// SPDX-License-Identifier: GPL-3.0-or-later
#include "saved_settings.hpp"

#include <algorithm>
#include <iterator>
#include <map>
#include <string_view>

namespace mhf::ps5 {
namespace {

// The frame rates the menu offers, and the console's.
constexpr std::string_view kFrameRates[] = {"30", "60", "90", "120", "150", "180"};
constexpr const char *kFrameRate = "120";

bool is_number(std::string_view text) {
    return !text.empty() && text.size() <= 4 && std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; });
}

} // namespace

std::vector<std::string> saved_settings_args(std::istream &in) {
    std::map<std::string, std::string> saved; // the last line of each name counts
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::size_t equals = line.find('=');
        if (equals != std::string::npos) saved[line.substr(0, equals)] = line.substr(equals + 1);
    }
    std::vector<std::string> args;
    auto value = [&](const std::string &name) -> const std::string * {
        const auto it = saved.find(name);
        return it == saved.end() ? nullptr : &it->second;
    };
    auto on = [&](const std::string &name) {
        const std::string *v = value(name);
        return v != nullptr && *v == "true";
    };
    // What is on for a new player: only the menu's "false" turns it off.
    auto on_by_default = [&](const std::string &name) {
        const std::string *v = value(name);
        return v == nullptr || *v != "false";
    };
    // A number, passed on unless it is the game's default.
    auto number = [&](const std::string &name, const char *flag, std::string_view default_value) {
        const std::string *v = value(name);
        if (v != nullptr && is_number(*v) && *v != default_value) args.insert(args.end(), {flag, *v});
    };

    // The controller bindings (the console has no keyboard). A line break or a space would end the argument early.
    if (const std::string *pad = value("padmap"); pad != nullptr && !pad->empty() && pad->find_first_of(" \n") == std::string::npos) {
        args.insert(args.end(), {"--padmap", *pad});
    }
    number("music-volume", "--music-volume", "");
    number("sfx-volume", "--sfx-volume", "");
    if (on("horn-songs")) args.push_back("--horn-songs");
    if (const std::string *place = value("horn-songs-place"); place != nullptr && !place->empty() &&
                                                            place->find_first_of(" \n") == std::string::npos) {
        args.insert(args.end(), {"--horn-songs-place", *place});
    }
    // Online play, chosen in the menu's Online tab (--online-menu): a server, and in it a private room or the public halls.
    auto plain = [](const std::string &v, std::size_t most) {
        return !v.empty() && v.size() <= most && std::all_of(v.begin(), v.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == ':' || c == '_';
        });
    };
    if (const std::string *server = value("server"); server != nullptr && plain(*server, 253)) {
        args.insert(args.end(), {"--adhoc-server", *server});
        if (const std::string *room = value("room"); room != nullptr && plain(*room, 32)) args.insert(args.end(), {"--adhoc-room", *room});
    }
    if (const std::string *hud = value("hud-size"); hud != nullptr && is_number(*hud) && std::stoi(*hud) < 100) {
        args.insert(args.end(), {"--hud-size", *hud});
    }
    // Of the display's settings only this one outlasts the game; the ones for taking pictures do not.
    if (const std::string *display = value("option.screenDisplay"); display != nullptr && *display == "no-names") {
        args.insert(args.end(), {"--screen-display", *display});
    }

    // The internal resolution and the frame rate (a file from before they were kept has neither: the title's own then).
    if (const std::string *scale = value("option.scale"); scale != nullptr && is_number(*scale) && std::stoi(*scale) >= 1 && std::stoi(*scale) <= 10) {
        args.insert(args.end(), {"--scale", *scale});
    }
    if (const std::string *fps = value("option.fps"); fps != nullptr && std::find(std::begin(kFrameRates), std::end(kFrameRates), *fps) != std::end(kFrameRates)) {
        args.insert(args.end(), {"--fps", *fps});
    }
    // The console's picture: the whole TV, smooth edges and the projected shadows, as measured on it with four players.
    if (on_by_default("option.widescreen")) args.push_back("--widescreen");
    if (on_by_default("option.smaa")) args.push_back("--smaa");
    if (const std::string *filter = value("option.textureFilter"); filter != nullptr && (*filter == "linear" || *filter == "nearest")) {
        args.insert(args.end(), {"--texture-filter", *filter});
    }
    // A texture pack's filtering (the pack itself comes from game_title.cpp's textures/<disc> folder).
    // Drawn unless the menu turned it off, which is kept without a pack too.
    if (const std::string *pack = value("option.texturePack"); pack != nullptr && *pack == "false") args.push_back("--texture-pack-off");
    // Its mipmaps are on unless turned off: without them a detailed pack shimmers far away (the guild hall from the village's
    // start, measured on the console 2026-12-16).
    if (const std::string *mips = value("option.packMipmaps"); mips == nullptr || *mips != "false") args.push_back("--pack-mipmaps");
    number("option.anisotropy", "--anisotropy", "16");
    // The shadows' settings travel even while they are off, so that turning them on in the menu finds them.
    if (on_by_default("option.projectedShadows")) args.push_back("--projected-shadows");
    if (const std::string *whole = value("option.wholeMapShadows"); whole != nullptr && *whole == "false") {
        args.push_back("--no-whole-map-shadows");
    }
    if (const std::string *ao = value("option.ambientOcclusion"); ao != nullptr && *ao == "false") {
        args.push_back("--no-ambient-occlusion");
    }
    // The fires' softer light and finer flames are on unless turned off.
    if (const std::string *fire = value("option.fire"); fire == nullptr || *fire != "original") args.insert(args.end(), {"--fire", "enhanced"});
    if (value("option.shadowQuality") == nullptr) args.insert(args.end(), {"--shadow-quality", "2"});
    number("option.shadowQuality", "--shadow-quality", "0");
    number("option.shadowDarkness", "--shadow-darkness", "50");
    if (on("option.hdr")) {
        args.insert(args.end(), {"--hdr", "1"});
        if (!on("option.hdrAdjusted")) args.push_back("--hdr-adjust"); // the first time: the game opens the page for it
    }
    number("option.hdrWhite", "--hdr-white", "203");
    number("option.hdrPeak", "--hdr-peak", "600");
    number("option.hdrEffects", "--hdr-effects", "400");

    // The game's enhancements (games/mhfu/host/main.cpp add_game_option).
    if (on("option.gatheringAssistance")) args.insert(args.end(), {"--gathering-indicators", "--auto-gathering-tools"});
    if (on("option.skipIntro")) args.push_back("--skip-intro");
    if (on("option.holdToGather")) args.push_back("--hold-to-gather");
    if (on("option.trueWeaponValues")) args.push_back("--true-weapon-values");
    if (on("option.fastSupplyBox")) args.push_back("--fast-supply-box");
    if (value("option.villageDrawDistance") == nullptr) args.insert(args.end(), {"--village-draw-distance", "400"}); // the menu's most
    number("option.villageDrawDistance", "--village-draw-distance", "100");
    if (on("option.sharpnessGauge")) args.push_back("--sharpness-gauge");
    if (on("option.fpsCounter")) args.push_back("--fps-counter");
    if (const std::string *tree = value("option.weaponTree"); tree != nullptr && (*tree == "1" || *tree == "2")) {
        args.push_back(*tree == "1" ? "--weapon-tree" : "--weapon-tree-all"); // discovered weapons only, or every one
    }
    if (on("option.loadouts")) args.push_back("--loadouts");
    if (on("option.fastTransitions")) args.push_back("--fast-transitions");
    // On unless turned off: otherwise the game stands still while the music it stops plays out.
    if (const std::string *music = value("option.smoothMusicChanges"); music == nullptr || *music != "false") args.push_back("--smooth-music-changes");
    if (on("option.questReturn")) args.push_back("--quest-return");
    if (on("option.keyQuests")) args.push_back("--key-quests");
    if (on("option.hallChat")) args.push_back("--hall-chat");
    if (on("option.damageNumbers")) args.push_back("--damage-numbers");
    // How the numbers look, kept even while they are off: the menu can turn them on while playing.
    if (on("option.damageOnlyMine")) args.push_back("--damage-only-mine");
    number("option.damageStyle", "--damage-style", "");
    number("option.damageSize", "--damage-size", "");
    number("option.damageDuration", "--damage-duration", "");
    number("option.damageSpread", "--damage-spread", "");
    if (on("option.monsterHealth")) args.push_back("--monster-health");
    if (on("option.monsterHealthNumbers")) args.push_back("--monster-health-numbers"); // shown only with the health on
    // The controller's vibration is on (normal) unless chosen otherwise.
    if (value("option.rumble") == nullptr) args.insert(args.end(), {"--rumble", "2"});
    number("option.rumble", "--rumble", "0");
    // The controller's light shows the health as embers unless chosen otherwise.
    if (const std::string *light = value("option.lightBar"); light == nullptr || *light == "true") args.insert(args.end(), {"--light-bar", "1"});
    number("option.lightBar", "--light-bar", "0");
    // The right stick turns the camera freely, on unless turned off: the game's own camera only jumps in steps.
    if (on_by_default("option.analogCamera")) args.push_back("--analog-camera");
    // The speeds even with the camera off: the menu can turn it on while playing.
    number("option.analogCameraTurnSpeed", "--analog-camera-turn-speed", "100");
    number("option.analogCameraTiltSpeed", "--analog-camera-tilt-speed", "100");
    number("option.analogAimSpeed", "--analog-aim-speed", "100");
    return args;
}

std::string saved_texture_pack(std::istream &in) {
    constexpr std::string_view kKey = "option.texturePackUsed=";
    std::string used;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.starts_with(kKey)) used = line.substr(kKey.size());
    }
    return used;
}

std::vector<std::string> texture_pack_args(const std::vector<PackChoice> &packs, const std::string &used, const std::string &started) {
    if (packs.empty()) return {};
    const auto find = [&](auto &&fits) {
        const auto at = std::find_if(packs.begin(), packs.end(), [&](const PackChoice &p) { return p.there && fits(p); });
        return at != packs.end() ? &*at : nullptr;
    };
    const PackChoice *one = find([&](const PackChoice &p) { return p.name == used; });
    if (one == nullptr) one = find([&](const PackChoice &p) { return p.file == started; });
    if (one == nullptr) one = find([](const PackChoice &) { return true; });
    std::vector<std::string> args;
    for (const PackChoice &p : packs) args.insert(args.end(), {&p == packs.data() ? "--texture-pack" : "--other-texture-pack", p.file, "--texture-pack-name", p.name});
    if (one != nullptr) args.insert(args.end(), {"--use-texture-pack", one->name});
    if (one == nullptr || (used.empty() && started.empty())) args.push_back("--texture-pack-off"); // the original textures
    return args;
}

std::string with_hdr_choice(std::istream &in, bool on) {
    std::string kept;
    for (std::string line; std::getline(in, line);) {
        if (!line.starts_with("option.hdr=")) kept += line + "\n";
    }
    return kept + "option.hdr=" + (on ? "true" : "false") + "\n";
}

std::string without_texture_choice(std::istream &in) {
    std::string kept;
    for (std::string line; std::getline(in, line);) {
        if (!line.starts_with("option.texturePackUsed=") && !line.starts_with("option.texturePack=")) kept += line + "\n";
    }
    return kept;
}

void add_extra_args(std::vector<std::string> &args, std::istream &extra) {
    std::vector<std::string> theirs;
    for (std::string line; std::getline(extra, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty() && line[0] != '#') theirs.push_back(line);
    }
    const auto has = [](const std::vector<std::string> &list, std::string_view what) { return std::find(list.begin(), list.end(), what) != list.end(); };
    if (has(theirs, "--logic-fps") && !has(theirs, "--fps")) {
        if (const auto saved = std::find(args.begin(), args.end(), "--fps"); saved != args.end()) args.erase(saved, std::min(saved + 2, args.end()));
    }
    args.insert(args.end(), theirs.begin(), theirs.end());
    if (!has(args, "--fps") && !has(args, "--logic-fps")) args.insert(args.end(), {"--fps", kFrameRate});
}

} // namespace mhf::ps5
