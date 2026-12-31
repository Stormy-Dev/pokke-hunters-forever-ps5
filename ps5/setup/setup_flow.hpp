// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// From the player's files, wherever they are, to a game that can start: looks for the disc image and texture packs, asks
// what only the player can decide, checks the disc and has its code made. MHForever's platforms/psp/setup does each of
// these; this is their order, and what the setup screen shows meanwhile. No game data and no file name goes into the log.

#include "setup_model.hpp"

#include "disc.hpp"
#include "places.hpp"
#include "search.hpp"

#include <array>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace mhf::ps5 {

class SetupArtBox;

// Makes the game's code from the checked disc. The one place that knows how; the setup only calls it.
class GameCode {
public:
    virtual ~GameCode() = default;
    // Whether the code in `folder` is this app's, whole, and made from this executable: then nothing has to be made.
    [[nodiscard]] virtual bool ready(const std::string &disc_id, const std::filesystem::path &folder, const std::filesystem::path &executable) = 0;
    // The steps make() reports, in their order. It is the one that calls extract_disc(), so extract is the first.
    [[nodiscard]] virtual std::vector<SetupStep> steps() const = 0;
    // On the work's thread, for every image that is not the one of the last start, also when ready() says yes: that does not read the
    // image, so only this can tell whether its code overlays are the ones the code was made from. If so it keeps the code, and reports
    // only the first step. The executable is already in `folder`. Whole or not at all: a file only gets its name once it is complete.
    [[nodiscard]] virtual SetupError make(const std::filesystem::path &image, const psp::setup::PreparedDisc &disc, const std::filesystem::path &folder,
                                          const psp::setup::Control &control) = 0;
    // Whether make() makes the code itself, so that it can be thrown away and made again; forget() removes it, and only it.
    [[nodiscard]] virtual bool can_be_made_again() const { return false; }
    virtual void forget(const std::filesystem::path &) {}
};

// Makes a texture pack from the disc's own textures. The setup only calls it.
class SharpTextures {
public:
    virtual ~SharpTextures() = default;
    [[nodiscard]] virtual std::filesystem::path file(const std::filesystem::path &folder) const = 0; // in the game's folder; there only once it is complete
    [[nodiscard]] virtual int minutes() const = 0;
    [[nodiscard]] virtual std::uint64_t bytes() const = 0;
    // On the work's thread, with the step sharpen. Called again after it was stopped it goes on where it was.
    // `rest`: empty at full speed; while the game plays, says after each short piece of work how many times as long to do nothing (UpscaleNet::pace).
    [[nodiscard]] virtual SetupError make(const std::filesystem::path &image, const std::filesystem::path &executable, const std::filesystem::path &folder,
                                          const psp::setup::Control &control, const std::function<float()> &rest) = 0;
};

struct SetupDrives {
    std::vector<psp::setup::Drive> drives;
    bool visible{true}; // false: the console shows this app no drives (ShadowMountPlus is missing or old)
};

struct SetupOptions {
    std::filesystem::path data;         // the app's folder: games/<disc>/, textures/<disc>/, disc.txt, setup.txt (what was used last)
    std::filesystem::path package_data; // files a store put into the app; may be empty
    std::vector<std::string> discs;     // the releases this app plays
    std::string asked;                  // a disc named for this run only ("ULES01213", "EU")
    bool afresh{};                      // as if no disc had been set up yet (for tests on the console)
    bool count_places{};                // log how much lies in each place the search goes through (takes as long again, and more)
    std::function<SetupDrives()> drives;
    std::function<void(const std::string &)> log;
    std::chrono::milliseconds pause{2000}; // between two searches
    // Whether the game's original icon can be made from this texture pack, for this disc: only then is the player asked about it. May be empty: no.
    std::function<bool(const std::filesystem::path &, const std::string &)> pack_has_icon;
    // Brings the icon the player wants to the home screen's tile, at the end of run(). True: the original one is on its way, and the screen says so. May be empty.
    std::function<bool(const struct ReadyGame &)> tile;
    std::function<bool()> hdr; // whether the display takes HDR; may wait for the setup's own picture to be there. May be empty: no.
    std::array<SharpTextures *, 2> sharp{}; // by SharpStrength; one that is missing is not offered
    // The disc's part, for tests without one.
    std::function<SetupError(const std::filesystem::path &, psp::setup::PreparedDisc &, const psp::setup::Control &)> prepare = psp::setup::prepare_disc;
};

struct ReadyGame {
    std::string disc;
    std::filesystem::path image, folder, executable;
    bool original_icon{};           // the player wants the game's original icon on the tile, not the app's own; it comes from `textures`
    std::filesystem::path textures; // a folder or a ZIP file; empty: without a pack
    // Both kinds, when both are there, for the game's menu to choose from: the disc's own sharpened ones and a pack of the player's.
    struct Sharp {
        std::filesystem::path file; // empty only where they cannot be made
        bool made{};                // the file is there
        bool behind{};              // it is being made while the game plays, and was not finished the last time
        bool use{true};             // then: used at once when they are done; false: only there to choose
    };
    std::array<Sharp, 2> sharp; // by SharpStrength
    std::filesystem::path pack;
    std::optional<bool> hdr;        // the player answered just now: it counts more than what the menu was left at
    bool textures_asked{};          // the player chose `textures` just now: it counts more than what the menu was left at
    bool textures_gone{};           // the chosen pack is not there now (its drive is not connected)
    psp::setup::SetupErrorCode textures_problem = psp::setup::SetupErrorCode::none; // why the player's pack is not used
};

// The disc a text names, by its number or its region ("ules-01213", "EU"); empty for none of `discs`.
[[nodiscard]] std::string named_disc(std::string_view text, const std::vector<std::string> &discs);

// What the game's menu decided about sharpening the disc's textures, for the next start: made before the game, made while it plays (gone on
// with at every start until it is done), or neither. `pack`: the player's own, which then needs no question.
enum class SharpWish { none, before, behind };
bool remember_sharp_wish(const std::filesystem::path &data, const std::string &disc, const std::filesystem::path &pack, SharpStrength strength, SharpWish wish);
// Up to version 1.1.2 there was one strength without a name. What it made is the soft one, and stays what the player has.
[[nodiscard]] SharpStrength unnamed_strength(const std::filesystem::path &folder);

class SetupFlow {
public:
    SetupFlow(SetupOptions options, GameCode &code);

    // The usual start: the same disc image as last time, its code there, and nothing new to ask. Takes no screen.
    [[nodiscard]] std::optional<ReadyGame> quick();
    // Everything else, on a thread of its own with the screen on `model`. `choose`: ask again for the disc and the texture
    // pack. False: the player closed the app.
    [[nodiscard]] bool run(SetupModel &model, SetupArtBox &art, bool choose, ReadyGame &game);

private:
    enum class Outcome { done, again, stopped };
    struct Chosen {
        std::filesystem::path file;
        std::string disc;
        psp::setup::Medium medium = psp::setup::Medium::internal;
        std::uint64_t size{};
    };

    [[nodiscard]] bool plays(const std::string &disc) const;
    [[nodiscard]] std::string wanted() const; // by `asked`, else disc.txt
    [[nodiscard]] psp::setup::Findings look(bool wide, const psp::setup::SearchLimits &limits, const std::atomic<bool> *stop,
                                            psp::setup::Search::Clock::time_point now = psp::setup::Search::Clock::now());
    [[nodiscard]] psp::setup::Findings first_look(bool choose, const std::atomic<bool> *stop);
    void count_places(const std::atomic<bool> *stop) const;
    [[nodiscard]] std::vector<psp::setup::PackHit> packs_for(const psp::setup::Findings &found, const std::string &disc) const;
    [[nodiscard]] bool new_pack(const std::vector<psp::setup::PackHit> &packs, const std::string &disc) const;
    // Why a pack for this disc cannot be used, when none can be.
    [[nodiscard]] psp::setup::SetupErrorCode pack_problem(const psp::setup::Findings &found, const std::string &disc) const;
    [[nodiscard]] bool offers_sharp(const std::vector<psp::setup::PackHit> &packs, const std::string &disc) const; // new to this player, who has no pack
    [[nodiscard]] std::optional<SharpStrength> chosen_sharp(const std::string &disc) const; // what the player starts with, made or not
    [[nodiscard]] std::optional<SharpStrength> wants_sharp(const std::string &disc) const;  // the same, when it is not made yet
    [[nodiscard]] SharpTextures *sharp(SharpStrength strength) const { return options_.sharp[static_cast<std::size_t>(strength)]; }
    [[nodiscard]] bool sharp_made(SharpStrength strength, const std::string &disc) const;
    void both_packs(const std::string &disc, const psp::setup::Findings &found, ReadyGame &game) const;
    [[nodiscard]] Outcome sharpen(SetupModel &model, const Chosen &chosen);
    void take_pack(const std::string &disc, const psp::setup::Findings &found, ReadyGame &game);
    [[nodiscard]] Outcome choose_disc(SetupModel &model, const psp::setup::Findings &found, bool choose, Chosen &chosen);
    [[nodiscard]] Outcome choose_pack(SetupModel &model, const psp::setup::Findings &found, bool choose, const std::string &disc);
    // Only with a texture pack that has the original icon: at the first setup, with a pack just chosen, and when asked to choose again.
    // Never asked: the app's own ("icon" in setup.txt: "original" or "own").
    [[nodiscard]] Outcome choose_hdr(SetupModel &model, bool choose);
    [[nodiscard]] Outcome choose_icon(SetupModel &model, const psp::setup::Findings &found, bool choose, const std::string &disc);
    void make_behind(const std::string &disc, SharpStrength strength, const std::vector<psp::setup::PackHit> &packs);
    [[nodiscard]] Outcome copy_from_usb(SetupModel &model, Chosen &chosen);
    [[nodiscard]] Outcome set_up(SetupModel &model, SetupArtBox &art, const Chosen &chosen);
    [[nodiscard]] Outcome tell(SetupModel &model, const SetupError &error, const std::filesystem::path &file);
    void show_what_is_missing(SetupModel &model, const psp::setup::Findings &found);
    [[nodiscard]] bool wait(const SetupModel &model, std::chrono::milliseconds time) const; // false: stopped
    [[nodiscard]] ReadyGame game_of(const Chosen &chosen, const psp::setup::Findings &found);
    void log(const std::string &line) const;

    SetupOptions options_;
    GameCode &code_;
    psp::setup::Search search_;
    psp::setup::Remembered remembered_;
    SetupDrives drives_;
    std::set<std::filesystem::path> declined_, bad_; // of this run: not to be copied, and not the disc's
    bool asked_disc_{}, asked_pack_{}, asked_icon_{};
    std::optional<bool> hdr_; // the answer of this run
    bool sharpened_{};     // just now
    bool sharpen_named_{}; // it is one of the steps on the screen already
    SetupErrorCode sharp_problem_ = SetupErrorCode::none; // why the disc's own textures were not sharpened
    std::string last_seen_;
};

} // namespace mhf::ps5
