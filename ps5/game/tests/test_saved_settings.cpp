// SPDX-License-Identifier: GPL-3.0-or-later
// The PS5 title's reading of the settings the game's menu saved (saved_settings.cpp).
#include "saved_settings.hpp"

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace {
int failures = 0;
#define EXPECT(c)                                                                                                     \
    do {                                                                                                              \
        if (!(c)) {                                                                                                   \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c);                                \
            ++failures;                                                                                               \
        }                                                                                                             \
    } while (0)

// `file` with the mipmaps, the finer fires, the smooth music changes and the console's picture (widescreen, SMAA, shadows, draw distance) and the analog camera turned off where it does not say: their default (on) is checked on its own.
std::string joined(const std::string &file) {
    std::istringstream in("option.packMipmaps=false\noption.fire=original\noption.smoothMusicChanges=false\n"
                          "option.widescreen=false\noption.smaa=false\noption.projectedShadows=false\noption.shadowQuality=0\noption.villageDrawDistance=100\noption.analogCamera=false\noption.rumble=0\noption.rumbleSteps=false\noption.lightBar=false\n" + file);
    std::string out;
    for (const std::string &a : mhf::ps5::saved_settings_args(in)) (out += a) += ' ';
    return out;
}
} // namespace

int main() {
    EXPECT(joined("").empty());
    std::istringstream nothing("");
    EXPECT((mhf::ps5::saved_settings_args(nothing) == std::vector<std::string>{"--widescreen", "--smaa", "--pack-mipmaps", "--projected-shadows", "--fire", "enhanced",
                                                                                 "--shadow-quality", "2", "--village-draw-distance", "400", "--smooth-music-changes", "--rumble", "2", "--light-bar", "1", "--analog-camera"})); // on unless turned off
    // What session.cpp save_controls writes (the keyboard left out on the console).
    const std::string file = "keymap=south=KeyK,east=KeyL\r\n"
                             "padmap=south=east,east=south\n"
                             "music-volume=40\nsfx-volume=100\n"
                             "horn-songs=true\nhorn-songs-place=top-left\nhud-size=100\n"
                             "option.widescreen=true\noption.smaa=false\noption.textureFilter=linear\n"
                             "option.packMipmaps=true\noption.anisotropy=4\n"
                             "option.projectedShadows=false\noption.wholeMapShadows=false\noption.shadowQuality=0\noption.shadowDarkness=70\noption.ambientOcclusion=false\noption.fire=enhanced\n"
                             "option.gatheringAssistance=false\noption.holdToGather=true\noption.analogCamera=true\n"
                             "option.analogCameraTurnSpeed=100\noption.analogCameraTiltSpeed=0\noption.analogAimSpeed=150\n"
                             "room=ABC\nserver=example.invalid\n";
    const std::string args = joined(file);
    EXPECT(args == "--padmap south=east,east=south --music-volume 40 --sfx-volume 100 --horn-songs --horn-songs-place top-left "
                   "--adhoc-server example.invalid --adhoc-room ABC "
                   "--widescreen --texture-filter linear --pack-mipmaps --anisotropy 4 --no-whole-map-shadows --no-ambient-occlusion --fire enhanced --shadow-darkness 70 --hold-to-gather "
                   "--analog-camera --analog-camera-tilt-speed 0 --analog-aim-speed 150 ");
    if (failures != 0) std::fprintf(stderr, "got: %s\n", args.c_str());
    // Bad values are left out; the last line of a name counts.
    // The monster health and its numbers (games/mhfu/host/main.cpp, monsterHealth).
    EXPECT(joined("option.monsterHealth=true\noption.monsterHealthNumbers=true\n") == "--monster-health --monster-health-numbers ");
    EXPECT(joined("option.monsterHealth=false\noption.monsterHealthNumbers=false\n").empty());
    EXPECT(joined("option.smoothMusicChanges=true\n") == "--smooth-music-changes ");
    EXPECT(joined("option.smoothMusicChanges=no\n") == "--smooth-music-changes "); // only "false" turns it off
    EXPECT(joined("option.skipIntro=true\n") == "--skip-intro ");
    EXPECT(joined("option.rumble=3\n") == "--rumble 3 ");
    EXPECT(joined("option.lightBar=2\n") == "--light-bar 2 ");
    EXPECT(joined("option.skipIntro=false\n").empty());
    // The options that came with MHForever 0.21.0.
    EXPECT(joined("option.fpsCounter=true\noption.weaponTree=1\noption.loadouts=true\noption.fastTransitions=true\n"
                  "option.questReturn=true\noption.keyQuests=true\noption.hallChat=true\n") ==
           "--fps-counter --weapon-tree --loadouts --fast-transitions --quest-return --key-quests --hall-chat ");
    EXPECT(joined("option.weaponTree=2\n") == "--weapon-tree-all ");
    EXPECT(joined("option.fpsCounter=false\noption.weaponTree=0\noption.loadouts=false\noption.damageNumbers=false\n").empty());
    EXPECT(joined("option.damageNumbers=true\noption.damageOnlyMine=true\noption.damageStyle=1\noption.damageSize=80\n"
                  "option.damageDuration=1200\noption.damageSpread=0\n") ==
           "--damage-numbers --damage-only-mine --damage-style 1 --damage-size 80 --damage-duration 1200 --damage-spread 0 ");
    // Online play: the server chosen in the Online tab, "" for Off; a room only with a server.
    EXPECT(joined("server=socom.cc\nroom=\n") == "--adhoc-server socom.cc ");
    EXPECT(joined("server=\nroom=ABC\n").empty());
    EXPECT(joined("server=bad host\n").empty());
    EXPECT(joined("server=10.0.0.5:27312\nroom=K7QF29XM\n") == "--adhoc-server 10.0.0.5:27312 --adhoc-room K7QF29XM ");
    EXPECT(joined("music-volume=loud\nhud-size=80\nhud-size=90\npadmap=a b\noption.analogCameraTiltSpeed=-5\n") == "--hud-size 90 ");
    // What came with the graphics presets: the resolution, the frame rate and the pack's switch. A file without them (above, or
    // from before) gives none of the three, and every setting of the player's in it counts as before.
    EXPECT(joined("option.scale=1\noption.fps=30\noption.texturePack=false\n") == "--scale 1 --fps 30 --texture-pack-off ");
    EXPECT(joined("option.scale=8\noption.fps=120\noption.texturePack=true\n") == "--scale 8 --fps 120 ");
    EXPECT(joined("option.scale=0\noption.fps=45\n").empty());
    EXPECT(joined("option.scale=11\noption.fps=fast\n").empty());
    {
        std::istringstream old("option.widescreen=true\noption.smaa=false\noption.projectedShadows=true\noption.wholeMapShadows=true\n"
                               "option.shadowQuality=1\noption.shadowDarkness=100\noption.villageDrawDistance=250\noption.fire=enhanced\n");
        EXPECT((mhf::ps5::saved_settings_args(old) == std::vector<std::string>{"--widescreen", "--pack-mipmaps", "--projected-shadows", "--fire", "enhanced", "--shadow-quality", "1",
                                                                                "--shadow-darkness", "100", "--village-draw-distance", "250", "--smooth-music-changes", "--rumble", "2", "--light-bar", "1", "--analog-camera"}));
    }
    EXPECT(joined("option.hdr=true\noption.hdrWhite=250\noption.hdrPeak=1400\noption.hdrEffects=0\n") ==
           "--hdr 1 --hdr-adjust --hdr-white 250 --hdr-peak 1400 --hdr-effects 0 ");
    EXPECT(joined("option.hdr=true\noption.hdrAdjusted=true\n") == "--hdr 1 ");
    {
        std::istringstream none(""), off("sfx-volume=50\noption.hdr=false\noption.hdrPeak=1400\n");
        EXPECT(mhf::ps5::with_hdr_choice(none, false) == "option.hdr=false\n");
        EXPECT(mhf::ps5::with_hdr_choice(off, true) == "sfx-volume=50\noption.hdrPeak=1400\noption.hdr=true\n");
    }
    EXPECT(joined("option.hdr=false\noption.hdrWhite=203\noption.hdrPeak=600\noption.hdrEffects=400\n").empty());
    // args.txt comes last and wins (the last one of an argument counts); the console's 120 only when nobody chose.
    const auto with = [](std::vector<std::string> args, const std::string &extra) {
        std::istringstream in(extra);
        mhf::ps5::add_extra_args(args, in);
        std::string out;
        for (const std::string &a : args) (out += a) += ' ';
        return out;
    };
    EXPECT(with({"--scale", "8"}, "") == "--scale 8 --fps 120 ");
    EXPECT(with({"--scale", "8", "--scale", "1", "--fps", "30"}, "") == "--scale 8 --scale 1 --fps 30 ");
    EXPECT(with({"--scale", "1", "--fps", "30"}, "# mine\r\n--scale\r\n4 \n\n--fps\n60\n") == "--scale 1 --fps 30 --scale 4 --fps 60 ");
    EXPECT(with({"--fps", "30", "--smaa"}, "--logic-fps\n60\n") == "--smaa --logic-fps 60 "); // it runs alone
    EXPECT(with({"--fps", "30"}, "--logic-fps\n60\n--fps\n120\n") == "--fps 30 --logic-fps 60 --fps 120 ");
    // The display without names is kept; no display at all is for a picture, and never how the game starts.
    EXPECT(joined("option.screenDisplay=no-names\n") == "--screen-display no-names ");
    EXPECT(joined("option.screenDisplay=all\n").empty());
    EXPECT(joined("option.screenDisplay=names-only\n").empty());
    EXPECT(joined("option.screenDisplay=off\n").empty());
    // Which of two texture packs the menu was left at, and the same file after the player chose anew before the game.
    const std::string left = "sfx-volume=50\r\noption.texturePack=false\noption.texturePackUsed=AI sharpened\r\noption.packMipmaps=true\n";
    std::istringstream one(left), two(left), none("option.texturePack=true\n");
    EXPECT(mhf::ps5::saved_texture_pack(one) == "AI sharpened" && mhf::ps5::saved_texture_pack(none).empty());
    EXPECT(mhf::ps5::without_texture_choice(two) == "sfx-volume=50\r\noption.packMipmaps=true\n");
    // The packs of the menu: what it was left at, else what was chosen before the game, else the first that is there.
    const auto packs = [](bool detailed, bool soft, bool own, const std::string &used, const std::string &started) {
        std::vector<mhf::ps5::PackChoice> all{{"AI detailed", "4.zip", detailed}, {"AI soft", "2.zip", soft}};
        if (own) all.push_back({"Texture pack", "mine", true});
        std::string text;
        for (const std::string &a : mhf::ps5::texture_pack_args(all, used, started)) text += a + " ";
        const std::string head = std::string("--texture-pack 4.zip --texture-pack-name AI detailed --other-texture-pack 2.zip --texture-pack-name AI soft ") +
                                 (own ? "--other-texture-pack mine --texture-pack-name Texture pack " : "");
        return text.starts_with(head) ? text.substr(head.size()) : "?";
    };
    EXPECT(packs(true, true, true, "AI soft", "mine") == "--use-texture-pack AI soft ");
    EXPECT(packs(false, true, false, "", "2.zip") == "--use-texture-pack AI soft ");
    EXPECT(packs(false, false, true, "AI detailed", "mine") == "--use-texture-pack Texture pack ");
    EXPECT(packs(true, false, true, "", "") == "--use-texture-pack AI detailed --texture-pack-off ");
    EXPECT(packs(false, false, false, "AI soft", "") == "--texture-pack-off ");
    std::printf("saved_settings: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
