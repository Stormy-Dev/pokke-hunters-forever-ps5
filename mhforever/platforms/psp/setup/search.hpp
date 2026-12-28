#pragma once

// Finds the player's disc image and texture packs in the places a console's owner puts files: a list of folders
// (places.hpp), each looked through to a depth of its own. A file is known by what is in it; its name and folder do not
// matter. A place that is not there is skipped, so a drive may come and go.

#include "releases.hpp"
#include "status.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace mhf::psp::setup {

// What a place is on. A game is not played from USB: the console takes the drive away in rest mode.
enum class Medium { internal, m2, usb };

struct Place {
    std::filesystem::path folder;
    int depth = 0; // 0: only the folder itself
    Medium medium = Medium::internal;
    bool wide = false; // a whole drive: looked through after all the others
};

enum class DiscState {
    ready,      // a whole image of a release this app plays; prepare_disc() still reads the game's code
    copying,    // still being copied: look again
    incomplete, // shorter than it should be, and not growing
    other_game, // another PSP disc, or a release this app has no code for
    other_version,
    compressed, // CSO, ZSO, DAX, CHD
    archived,   // an image inside a ZIP
    unreadable,
};

struct DiscHit {
    std::filesystem::path file;
    DiscState state = DiscState::unreadable;
    std::uint64_t size = 0, needed = 0; // bytes there, and in a whole image (0: not known)
    std::string disc_id, version;       // from the image, as far as it can be read
    const Release *release = nullptr;   // when it is one of ours
    Medium medium = Medium::internal;

    [[nodiscard]] bool must_be_copied() const { return medium == Medium::usb; }
};

struct PackHit {
    std::filesystem::path path;     // the folder with textures.ini, or the archive
    bool zipped = false;            // read where it is, as a folder is
    SetupErrorCode problem = SetupErrorCode::none; // why it cannot be used (an archive's): explain() says what to do
    std::vector<std::string> discs; // the releases it says it is for; empty: it does not say
    bool copying = false;           // still being copied
    Medium medium = Medium::internal;

    [[nodiscard]] bool names(const std::string &disc_id) const;
};

struct Findings {
    std::vector<DiscHit> discs; // those ready first, of these the ones on the best drive; else as found
    std::vector<PackHit> packs;
    bool cut_short = false; // the limits ended it before everything was looked at
    std::size_t looked_at = 0;
};

struct SearchLimits {
    std::size_t entries = 200000; // files and folders: a full drive in about the time below, as measured on a PS5
    std::size_t folder = 2000;    // a folder with more waits until the others as deep in are done
    std::chrono::milliseconds time{6000};
};

class Search {
public:
    using Clock = std::chrono::steady_clock;

    // Looks through the places. Call it again (a second or two later) while there is nothing ready: what is still being
    // copied is told apart from what stays half by what changed since the last time. `stop` ends it like the limits do.
    [[nodiscard]] Findings look(const std::vector<Place> &places, const SearchLimits &limits = {}, const std::atomic<bool> *stop = nullptr,
                                Clock::time_point now = Clock::now());

    // What a file or folder is now, without a search: false when it is not there or nothing of ours.
    [[nodiscard]] bool disc_at(const std::filesystem::path &file, DiscHit &hit, Clock::time_point now = Clock::now());
    [[nodiscard]] bool pack_at(const std::filesystem::path &path, PackHit &hit, Clock::time_point now = Clock::now());

private:
    struct Seen {
        std::uint64_t size = 0;
        std::filesystem::file_time_type written;
        Clock::time_point since; // it has been like this from then on
        bool twice = false;      // seen like this before
    };
    enum class Change { changing, settled, still };
    Change change_of(const std::filesystem::path &file, std::uint64_t size, Clock::time_point now);
    void probe(const std::filesystem::path &file, std::uint64_t size, Medium medium, Findings &out, Clock::time_point now);

    std::map<std::filesystem::path, Seen> seen_;
};

// What to tell the player about a file that was found but cannot be used; none for one that is ready or being copied.
[[nodiscard]] SetupError explain(const DiscHit &hit);
[[nodiscard]] SetupError explain(const PackHit &hit);

// The one thing to tell about a search without a disc that is ready, the most useful first; none when nothing speaks
// against waiting. Another game's image is no mistake of the player's: it is only named when the search is over, that is
// not while the app keeps looking (`still_looking`).
[[nodiscard]] SetupError problem_of(const Findings &found, bool still_looking);

// Of several packs the one to offer first for a disc: one that names it, else one that names none, else another release's
// (the regions share nearly all their textures). nullptr: none that can be used now.
[[nodiscard]] const PackHit *best_pack(const std::vector<PackHit> &packs, const std::string &disc_id);

// What was used the last time, to look there first: a small text file of the app's, a line each.
struct Remembered {
    std::map<std::string, std::string> values;
    static Remembered load(const std::filesystem::path &file);
    [[nodiscard]] bool save(const std::filesystem::path &file) const;
};

} // namespace mhf::psp::setup
