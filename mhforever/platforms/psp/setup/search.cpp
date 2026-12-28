#include "search.hpp"

#include "files.hpp"
#include "disc.hpp"
#include "iso9660.hpp"
#include "param_sfo.hpp"
#include "zip_archive.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <deque>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <string_view>
#include <system_error>

namespace mhf::psp::setup {

namespace fs = std::filesystem;
using Clock = Search::Clock;

namespace {

constexpr std::uint64_t kVolume = 16ull * IsoImage::kSectorSize; // where an ISO's first descriptor is
constexpr std::uint64_t kLargeFile = 64ull << 20;                // from here on a file is looked into whatever its name
constexpr std::uint64_t kLargestDisc = 2200ull << 20;            // more than a UMD holds: another console's disc
constexpr std::uint64_t kLargestIni = 8ull << 20;
constexpr std::chrono::seconds kSettled{10};                     // written this long ago: not being copied any more
constexpr std::chrono::seconds kGivenUp{30};                     // half a copy that has not grown for so long stays half

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool one_of(const std::string &extension, std::initializer_list<const char *> list) {
    return std::any_of(list.begin(), list.end(), [&](const char *e) { return extension == e; });
}

bool is_pack_ini(const std::string &name) {
    const std::string n = lower(name);
    return n.starts_with("textures") && n.ends_with(".ini");
}

// Folders no one puts a game in: the system's own, and hidden ones.
bool skipped(const std::string &name) {
    const std::string n = lower(name);
    return n.empty() || n.front() == '.' || n.front() == '$' || n == "system volume information" || n == "lost+found" ||
           n.starts_with("sce_");
}

// Whether an ini is a texture pack's: other programs have files of this name.
bool reads_as_pack(std::string_view text) {
    return text.find("[hashes]") != std::string_view::npos || text.find("[options]") != std::string_view::npos ||
           text.find("[games]") != std::string_view::npos;
}

bool starts_as_zip(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    char head[4]{};
    in.read(head, sizeof head);
    return in.gcount() == 4 && std::memcmp(head, "PK\3\4", 4) == 0;
}

// The disc ids in a path: "TEXTURES/ULUS10391/" is for that release.
void add_disc_ids(const std::string &path, std::vector<std::string> &out) {
    for (std::size_t at = 0; at + 9 <= path.size(); ++at) {
        std::string id = path.substr(at, 9);
        std::transform(id.begin(), id.end(), id.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        const bool letters = std::all_of(id.begin(), id.begin() + 4, [](unsigned char c) { return std::isupper(c) != 0; });
        const bool digits = std::all_of(id.begin() + 4, id.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
        if (letters && digits && (id[0] == 'U' || id[0] == 'N') && std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
    }
}

} // namespace

bool PackHit::names(const std::string &disc_id) const { return std::find(discs.begin(), discs.end(), disc_id) != discs.end(); }

// How the file changed since it was last looked at. A clock that is wrong or in another time zone (sticks) only costs a
// second look.
Search::Change Search::change_of(const fs::path &file, std::uint64_t size, Clock::time_point now) {
    std::error_code ec;
    const fs::file_time_type written = fs::last_write_time(file, ec);
    const auto [it, first] = seen_.try_emplace(file, Seen{size, written, now, false});
    Seen &seen = it->second;
    if (!first) {
        if (seen.size != size || seen.written != written) seen = {size, written, now, false};
        else if (now > seen.since) seen.twice = true;
    }
    if (now - seen.since >= kGivenUp) return Change::still;
    const auto age = fs::file_time_type::clock::now() - written;
    if (!ec && age >= kGivenUp) return Change::still;
    return seen.twice || (!ec && age >= kSettled) ? Change::settled : Change::changing;
}

bool Search::disc_at(const fs::path &file, DiscHit &hit, Clock::time_point now) {
    std::error_code ec;
    const std::uint64_t size = fs::file_size(file, ec);
    if (ec) return false;
    hit = {};
    hit.file = file;
    hit.size = size;
    const std::string extension = lower(shown(file.extension()));
    std::ifstream in(file, std::ios::binary);
    std::array<char, 8> head{};
    in.read(head.data(), head.size());
    const std::string_view magic(head.data(), static_cast<std::size_t>(in.gcount()));
    if (magic.starts_with("CISO") || magic.starts_with("ZISO") || magic.starts_with("JISO") || magic.starts_with(std::string_view("DAX\0", 4)) ||
        magic.starts_with("MComprHD")) {
        hit.state = change_of(file, size, now) == Change::changing ? DiscState::copying : DiscState::compressed;
        return true;
    }

    const Change change = change_of(file, size, now);
    const DiscState half = change == Change::still ? DiscState::incomplete : DiscState::copying;
    std::array<unsigned char, 84> volume{};
    in.clear();
    in.seekg(static_cast<std::streamoff>(kVolume));
    in.read(reinterpret_cast<char *>(volume.data()), volume.size());
    const bool whole_head = static_cast<std::size_t>(in.gcount()) == volume.size();
    if (!whole_head || volume[0] != 1 || std::memcmp(volume.data() + 1, "CD001", 5) != 0) {
        if (extension != ".iso" || size > kLargestDisc) return false;
        // An .iso with nothing at its start yet: a copy that has just begun, or one whose room was only set aside.
        hit.state = change == Change::changing || !whole_head ? half : DiscState::unreadable;
        return true;
    }
    hit.needed = std::uint64_t(volume[80] | volume[81] << 8 | volume[82] << 16 | std::uint32_t(volume[83]) << 24) * IsoImage::kSectorSize;
    if (hit.needed > kLargestDisc) return false;
    try {
        IsoImage image(file);
        const std::uint64_t needed = needed_size(image);
        if (needed > size) {
            hit.needed = std::max(hit.needed, needed);
            hit.state = half;
            return true;
        }
        const auto sfo = image.find("/PSP_GAME/PARAM.SFO");
        if (!sfo) return false; // some other disc: not a PSP game, and none of our business
        if (sfo->size > (1u << 20)) {
            hit.state = DiscState::unreadable;
            return true;
        }
        const auto param = ParamSfo::parse(image.read_file(*sfo, 0, sfo->size));
        if (!param) {
            hit.state = change == Change::changing ? DiscState::copying : DiscState::unreadable;
            return true;
        }
        hit.disc_id = param->string("DISC_ID");
        hit.version = param->string("DISC_VERSION");
        hit.release = release_of(hit.disc_id);
        if (hit.release == nullptr) hit.state = DiscState::other_game;
        else if (hit.version != hit.release->version) hit.state = DiscState::other_version;
        else hit.state = change == Change::changing ? DiscState::copying : DiscState::ready;
        return true;
    } catch (const std::exception &) {
        // Its table of contents is cut off or not there yet.
        hit.state = size < hit.needed || change == Change::changing ? half : DiscState::unreadable;
        return true;
    }
}

bool Search::pack_at(const fs::path &path, PackHit &hit, Clock::time_point now) {
    std::error_code ec;
    hit = {};
    hit.path = path;
    add_disc_ids(shown(path.filename()), hit.discs);
    const auto add_games = [&](std::string_view text) { // [games] lists ids too
        const std::size_t games = text.find("[games]");
        if (games != std::string_view::npos) {
            add_disc_ids(std::string(text.substr(games, text.find("\n[", games + 1) - games)), hit.discs);
        }
    };
    if (fs::is_directory(path, ec)) {
        bool found = false;
        fs::directory_iterator it(path, ec);
        for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
            std::error_code file_ec;
            if (!is_pack_ini(shown(it->path().filename())) || !it->is_regular_file(file_ec)) continue;
            std::ifstream in(it->path(), std::ios::binary);
            std::string text(std::min<std::uint64_t>(it->file_size(file_ec), kLargestIni), '\0');
            if (file_ec) continue;
            in.read(text.data(), static_cast<std::streamsize>(text.size()));
            text.resize(static_cast<std::size_t>(in.gcount()));
            if (!reads_as_pack(text)) continue;
            found = true;
            add_games(text);
        }
        // Its images come one by one while it is copied: a folder changes with each file put in it.
        if (found) hit.copying = change_of(path, 0, now) == Change::changing;
        return found;
    }
    const std::uint64_t size = fs::file_size(path, ec);
    if (ec || lower(shown(path.extension())) != ".zip") return false;
    hit.zipped = true;
    const Change change = change_of(path, size, now);
    hit.copying = change == Change::changing;
    const auto zip = textures::ZipArchive::open(path); // its list is at the end: not there while it is copied
    if (!zip) {
        // Broken, or half a copy. Only the names around it can say that it was to be a pack; else it is no business of ours.
        const bool ours = !hit.discs.empty() || lower(shown(path)).find("texture") != std::string::npos;
        if (!ours || !starts_as_zip(path)) return false;
        hit.copying = change != Change::still;
        hit.problem = SetupErrorCode::pack_unreadable;
        return true;
    }
    bool found = false;
    for (const auto &entry : zip->entries()) {
        const std::size_t slash = entry.name.rfind('/');
        if (!is_pack_ini(entry.name.substr(slash == std::string::npos ? 0 : slash + 1)) || entry.name.find("__MACOSX/") != std::string::npos) continue;
        std::vector<std::uint8_t> bytes;
        if (!entry.readable()) {
            hit.problem = SetupErrorCode::pack_unsupported;
        } else if (entry.size > kLargestIni || !zip->read(entry, bytes)) {
            hit.problem = SetupErrorCode::pack_unreadable;
        } else {
            const std::string text(bytes.begin(), bytes.end());
            if (!reads_as_pack(text)) continue;
            add_games(text);
        }
        found = true;
        add_disc_ids(entry.name, hit.discs);
    }
    // Some programs lock only the images.
    if (std::any_of(zip->entries().begin(), zip->entries().end(), [](const auto &e) { return !e.readable(); })) hit.problem = SetupErrorCode::pack_unsupported;
    return found;
}

void Search::probe(const fs::path &file, std::uint64_t size, Medium medium, Findings &out, Clock::time_point now) {
    const std::string extension = lower(shown(file.extension()));
    if (extension == ".zip") {
        PackHit pack;
        if (pack_at(file, pack, now)) {
            pack.medium = medium;
            out.packs.push_back(std::move(pack));
            return;
        }
        const auto zip = textures::ZipArchive::open(file);
        if (!zip || !std::any_of(zip->entries().begin(), zip->entries().end(), [](const auto &e) { return lower(e.name).ends_with(".iso"); })) return;
        DiscHit hit;
        hit.file = file;
        hit.size = size;
        hit.state = DiscState::archived;
        hit.medium = medium;
        out.discs.push_back(std::move(hit));
        return;
    }
    if (size < kLargeFile && !one_of(extension, {".iso", ".cso", ".zso", ".jso", ".dax", ".chd"})) return;
    DiscHit disc;
    if (disc_at(file, disc, now)) {
        disc.medium = medium;
        out.discs.push_back(std::move(disc));
    }
}

Findings Search::look(const std::vector<Place> &places, const SearchLimits &limits, const std::atomic<bool> *stop, Clock::time_point now) {
    struct Folder {
        fs::path path;
        int depth;
        Medium medium;
        bool top; // a place itself, not a folder found in one
        int level = 0;
        bool large = false; // looked into before, and put off
    };
    Findings out;
    const auto started = Clock::now();
    std::map<fs::path, int> walked; // the folders looked into, and how deep they were followed: places may overlap
    const auto spent = [&] {
        out.cut_short = out.cut_short || out.looked_at >= limits.entries || Clock::now() - started >= limits.time ||
                        (stop != nullptr && stop->load(std::memory_order_relaxed));
        return out.cut_short;
    };
    const auto walk = [&](std::deque<Folder> first_level) {
        // Level by level over all the places, the largest folders of each level last: a full drive only ever costs what lies
        // deep in it, and an image near the top is found before any limit.
        std::map<std::pair<int, bool>, std::deque<Folder>> todo;
        todo[{0, false}] = std::move(first_level);
        while (!todo.empty() && !spent()) {
            auto &next = todo.begin()->second;
            if (next.empty()) {
                todo.erase(todo.begin());
                continue;
            }
            const Folder folder = std::move(next.front());
            next.pop_front();
            std::error_code ec;
            const fs::path real = fs::weakly_canonical(folder.path, ec);
            const auto [known, first] = walked.try_emplace(ec ? folder.path : real, folder.depth);
            const int before = first ? -1 : known->second;
            if (!first) {
                if (known->second >= folder.depth) continue;
                known->second = folder.depth; // only its folders again, to go further down
            }
            struct Item {
                fs::path path;
                std::uint64_t size;
                bool folder;
            };
            std::vector<Item> items;
            bool pack_ini = false, installed = false, put_off = false;
            std::size_t entries = 0;
            ec.clear();
            fs::directory_iterator it(folder.path, ec);
            for (; !ec && it != fs::directory_iterator() && !spent(); it.increment(ec)) {
                ++out.looked_at;
                put_off = !folder.large && !pack_ini && !installed && ++entries > limits.folder;
                if (put_off) break;
                std::error_code item_ec;
                const std::string name = shown(it->path().filename());
                installed = installed || lower(name) == "eboot.bin" || lower(name) == "sce_sys";
                if (it->is_directory(item_ec)) {
                    if (folder.depth > 0 && !skipped(name) && !it->is_symlink(item_ec)) items.push_back({it->path(), 0, true});
                } else if (first && name.front() != '.' && it->is_regular_file(item_ec)) { // "._game.iso" is what a Mac leaves beside it
                    const std::uint64_t size = it->file_size(item_ec);
                    if (!item_ec) items.push_back({it->path(), size, false});
                    pack_ini = pack_ini || is_pack_ini(name);
                }
            }
            if (put_off) {
                if (before < 0) walked.erase(known);
                else known->second = before;
                Folder later = folder;
                later.large = true;
                todo[{folder.level, true}].push_back(std::move(later));
                continue;
            }
            if (installed && !folder.top) continue; // a console game: thousands of files, none of them the player's
            std::sort(items.begin(), items.end(), [](const Item &a, const Item &b) { return a.path < b.path; });
            PackHit pack;
            if (pack_ini && pack_at(folder.path, pack, now)) {
                known->second = std::numeric_limits<int>::max(); // thousands of images: nothing else is in there
                pack.medium = folder.medium;
                out.packs.push_back(std::move(pack));
                continue;
            }
            for (const Item &item : items) {
                if (item.folder) todo[{folder.level + 1, false}].push_back({item.path, folder.depth - 1, folder.medium, false, folder.level + 1});
                else if (stop == nullptr || !stop->load(std::memory_order_relaxed)) probe(item.path, item.size, folder.medium, out, now);
            }
        }
    };
    for (const bool wide : {false, true}) {
        std::deque<Folder> todo;
        for (const Place &p : places) {
            if (p.wide == wide) todo.push_back({p.folder, p.depth, p.medium, true});
        }
        walk(std::move(todo));
    }
    std::stable_sort(out.discs.begin(), out.discs.end(), [](const DiscHit &a, const DiscHit &b) {
        const bool ready_a = a.state == DiscState::ready, ready_b = b.state == DiscState::ready;
        return ready_a != ready_b ? ready_a : ready_a && a.medium < b.medium;
    });
    std::stable_sort(out.packs.begin(), out.packs.end(), [](const PackHit &a, const PackHit &b) { return a.medium < b.medium; });
    return out;
}

SetupError explain(const DiscHit &hit) {
    constexpr const char *kPutPlainImage = "Copy a plain .iso of your own Monster Hunter Freedom Unite disc (USA or Europe).";
    const std::string name = "\"" + shown(hit.file.filename()) + "\"";
    switch (hit.state) {
    case DiscState::ready:
    case DiscState::copying: return {};
    case DiscState::incomplete:
        return {SetupErrorCode::disc_incomplete, name + " is not complete.", "Copy the .iso again and wait until the copy has finished."};
    case DiscState::other_game:
        return {SetupErrorCode::other_game, name + " is another game" + (hit.disc_id.empty() ? std::string() : " (" + hit.disc_id + ")") + ".",
                kPutPlainImage};
    case DiscState::other_version:
        return {SetupErrorCode::other_version,
                name + " is version " + hit.version + " of the game (" + hit.disc_id + "). Only version " +
                    (hit.release != nullptr ? hit.release->version : std::string("1.01")) + " works.",
                kPutPlainImage};
    case DiscState::compressed:
        return {SetupErrorCode::disc_compressed, name + " is a compressed disc image.", "Turn it into a plain .iso on a computer, then copy that."};
    case DiscState::archived:
        return {SetupErrorCode::disc_archived, "The disc image is inside " + name + ".", "Unpack it on a computer, then copy the .iso."};
    case DiscState::unreadable: break;
    }
    return {SetupErrorCode::disc_unreadable, name + " is not a disc image that can be read.", kPutPlainImage};
}

SetupError explain(const PackHit &hit) {
    if (hit.copying || hit.problem == SetupErrorCode::none) return {};
    const std::string name = "The texture pack \"" + shown(hit.path.filename()) + "\"";
    if (hit.problem == SetupErrorCode::pack_unsupported) {
        return {hit.problem, name + " has a password or is compressed in a way that is not supported.",
                "Unpack it on a computer and copy the folder, or make an ordinary ZIP file of it. The game also runs without it."};
    }
    return {hit.problem, name + " is damaged or not complete.", "Copy it again and wait until the copy has finished. The game also runs without it."};
}

SetupError problem_of(const Findings &found, bool still_looking) {
    for (const DiscState state : {DiscState::ready, DiscState::copying, DiscState::other_version, DiscState::incomplete, DiscState::archived,
                                  DiscState::compressed, DiscState::unreadable, DiscState::other_game}) {
        if (state == DiscState::other_game && still_looking) continue;
        const auto hit = std::find_if(found.discs.begin(), found.discs.end(), [&](const DiscHit &d) { return d.state == state; });
        if (hit != found.discs.end()) return explain(*hit);
    }
    if (found.cut_short) {
        return {SetupErrorCode::search_cut_short, "Not everything on the drives was looked at.",
                "Put the .iso into the folder this screen names: it is always found there."};
    }
    return {};
}

const PackHit *best_pack(const std::vector<PackHit> &packs, const std::string &disc_id) {
    const PackHit *best = nullptr;
    int most = -1;
    for (const PackHit &p : packs) {
        if (p.copying || p.problem != SetupErrorCode::none) continue;
        const bool ours = std::any_of(p.discs.begin(), p.discs.end(), [](const std::string &id) { return release_of(id) != nullptr; });
        if (!ours && !p.discs.empty()) continue; // another game's
        const int points = (p.names(disc_id) ? 4 : p.discs.empty() ? 2 : 0) + (p.zipped ? 0 : 1); // the same pack in both: the folder
        if (points > most) {
            most = points;
            best = &p;
        }
    }
    return best;
}

Remembered Remembered::load(const fs::path &file) {
    Remembered r;
    std::ifstream in(file, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        const std::size_t tab = line.find('\t');
        if (tab != std::string::npos && tab != 0) r.values[line.substr(0, tab)] = line.substr(tab + 1);
    }
    return r;
}

bool Remembered::save(const fs::path &file) const {
    std::string text;
    for (const auto &[key, value] : values) {
        if (key.find_first_of("\t\n") == std::string::npos && value.find('\n') == std::string::npos) text += key + '\t' + value + '\n';
    }
    return !write_whole(file, {reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
}

} // namespace mhf::psp::setup
