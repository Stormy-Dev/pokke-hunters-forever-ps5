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
                          "option.widescreen=false\noption.smaa=false\noption.projectedShadows=false\noption.shadowQuality=0\noption.villageDrawDistance=100\noption.analogCamera=false\n" + file);
    std::string out;
    for (const std::string &a : mhf::ps5::saved_settings_args(in)) (out += a) += ' ';
    return out;
}
} // namespace

int main() {
    EXPECT(joined("").empty());
    std::istringstream nothing("");
    EXPECT((mhf::ps5::saved_settings_args(nothing) == std::vector<std::string>{"--widescreen", "--smaa", "--pack-mipmaps", "--projected-shadows", "--fire", "enhanced",
                                                                                 "--shadow-quality", "2", "--village-draw-distance", "400", "--smooth-music-changes", "--analog-camera"})); // on unless turned off
    // What session.cpp save_controls writes (the keyboard left out on the console).
    const std::string file = "keymap=south=KeyK,east=KeyL\r\n"
                             "padmap=south=east,east=south\n"
                             "music-volume=40\nsfx-volume=100\n"
                             "horn-songs=true\nhorn-songs-place=top-left\nhud-size=100\n"
                             "option.widescreen=true\noption.smaa=false\noption.textureFilter=linear\n"
                             "option.packMipmaps=true\noption.anisotropy=4\n"
                             "option.projectedShadows=false\noption.wholeMapShadows=false\noption.shadowQuality=0\noption.shadowDarkness=70\noption.ambientOcclusion=false\noption.fire=enhanced\n"
                             "option.gatheringAssistance=false\noption.holdToGather=true\noption.analogCamera=true\n"
                             "option.analogCameraTurnSpeed=100\noption.analogCameraTiltSpeed=0\n"
                             "room=ABC\nserver=example.invalid\n";
    const std::string args = joined(file);
    EXPECT(args == "--padmap south=east,east=south --music-volume 40 --sfx-volume 100 --horn-songs --horn-songs-place top-left "
                   "--adhoc-server example.invalid --adhoc-room ABC "
                   "--widescreen --texture-filter linear --pack-mipmaps --anisotropy 4 --no-whole-map-shadows --no-ambient-occlusion --fire enhanced --shadow-darkness 70 --hold-to-gather "
                   "--analog-camera --analog-camera-tilt-speed 0 ");
    if (failures != 0) std::fprintf(stderr, "got: %s\n", args.c_str());
    // Bad values are left out; the last line of a name counts.
    // The monster health and its numbers (games/mhfu/host/main.cpp, monsterHealth).
    EXPECT(joined("option.monsterHealth=true\noption.monsterHealthNumbers=true\n") == "--monster-health --monster-health-numbers ");
    EXPECT(joined("option.monsterHealth=false\noption.monsterHealthNumbers=false\n").empty());
    EXPECT(joined("option.smoothMusicChanges=true\n") == "--smooth-music-changes ");
    EXPECT(joined("option.smoothMusicChanges=no\n") == "--smooth-music-changes "); // only "false" turns it off
    EXPECT(joined("option.skipIntro=true\n") == "--skip-intro ");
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
    std::printf("saved_settings: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
