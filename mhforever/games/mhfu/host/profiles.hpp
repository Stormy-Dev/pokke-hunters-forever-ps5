#pragma once

// Saves per player (--profiles DIR, split screen with players joining): where the host knows who holds a controller
// (host::GamepadInfo::profile, "user-<id>" for a PS5 user), that player's hunter lives in a save folder of their own,
// whichever seat they take. DIR/players.txt says which profile plays from which folder ("user-1=/data/.../memstick", a
// line each); a profile without a line plays from DIR/<profile>/memstick. The console's first save (--memstick, from
// before profiles) stays the save of the player who starts the program, as long as no other profile has claimed it.
// (players.txt.bak is the same list again, for when the first is found empty or gone.)
// Nothing here moves or deletes a save: a copy goes into a folder that does not exist yet. Apart from the game so it can
// be tested without it.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mhf::mhfu {

// A profile as a folder name: letters, digits, '-' and '_' stay, anything else becomes '_' (nothing climbs out of DIR).
[[nodiscard]] inline std::string profile_folder(std::string_view profile) {
    std::string out;
    for (const char c : profile) {
        const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        out += safe ? c : '_';
    }
    return out;
}

// A profile's ad hoc MAC address: the same every time for the same profile, different for different ones, a locally
// administered address (02: and five bytes of a 64-bit FNV-1a hash, as the runtime makes one from a nickname), so two
// players never share a hunter's identity on the network.
[[nodiscard]] inline std::array<std::uint8_t, 6> profile_mac(std::string_view profile) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    for (const char c : std::string("mhf-adhoc-mac/") + std::string(profile)) {
        h ^= static_cast<std::uint8_t>(c);
        h *= 0x100000001B3ull;
    }
    std::array<std::uint8_t, 6> mac{};
    mac[0] = 0x02;
    for (std::size_t i = 1; i < mac.size(); ++i) mac[i] = static_cast<std::uint8_t>(h >> (8u * (i - 1u)));
    return mac;
}

// Whether a save folder holds a save: something in its PSP/SAVEDATA.
[[nodiscard]] inline bool has_save(const std::filesystem::path &memstick) {
    std::error_code ec;
    const std::filesystem::path saves = memstick / "PSP" / "SAVEDATA";
    if (!std::filesystem::is_directory(saves, ec)) return false;
    return std::filesystem::directory_iterator(saves, ec) != std::filesystem::directory_iterator();
}

// A folder a save is being written in: the runtime stages a save in ".mhf-write-<n>.tmp" next to it and removes the
// folder once the save's files are in place (platforms/psp/runtime/src/hle_savedata.cpp).
[[nodiscard]] inline bool save_staging(const std::filesystem::path &name) {
    const std::string s = name.filename().string();
    return s.starts_with(".mhf-write-") && s.ends_with(".tmp");
}

// What a save folder holds: every folder and file under it (relative), with the file's size and every entry's time of
// last change. A folder's time changes when a file in it is added, renamed or removed, so two equal lists taken before
// and after reading it mean no save was written meanwhile.
struct SaveEntry {
    std::filesystem::path path;
    bool folder{};
    std::uintmax_t size{};
    std::filesystem::file_time_type time{};
    bool operator==(const SaveEntry &) const = default;
};
// Empty when it cannot be listed whole, or while a save is being written in it. (A save takes moments: a staging folder
// that nothing has touched for a minute was left by one cut short, and is no part of the save.)
[[nodiscard]] inline std::optional<std::vector<SaveEntry>> save_entries(const std::filesystem::path &dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    std::vector<SaveEntry> out;
    out.push_back({fs::path(), true, 0, fs::last_write_time(dir, ec)});
    if (ec) return std::nullopt;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::directory_entry &e = *it;
        if (save_staging(e.path())) {
            const auto touched = fs::last_write_time(e.path(), ec);
            if (ec || fs::file_time_type::clock::now() - touched < std::chrono::minutes(1)) return std::nullopt;
            it.disable_recursion_pending();
            continue;
        }
        SaveEntry entry;
        entry.path = e.path().lexically_relative(dir);
        entry.folder = e.is_directory(ec);
        if (!ec && !entry.folder && !e.is_regular_file(ec)) continue; // links and the like are not part of a save
        if (!ec && !entry.folder) entry.size = fs::file_size(e.path(), ec);
        if (!ec) entry.time = fs::last_write_time(e.path(), ec);
        if (ec) return std::nullopt; // gone while listing: being written
        out.push_back(std::move(entry));
    }
    if (ec) return std::nullopt;
    std::sort(out.begin(), out.end(), [](const SaveEntry &a, const SaveEntry &b) { return a.path < b.path; });
    return out;
}

// Copies the save folder `from` to `to`, which must not exist yet: into a folder next to it first, which is then renamed,
// so `to` is whole or not there. `from` may be in play meanwhile (its player saving): a copy counts only when `from` held
// the same before and after it and no save was being written, else it is thrown away and made again a little later, up
// to `attempts` times. False (nothing left behind, `from` untouched) when `to` exists or no copy came out whole. `copied`
// (tests) runs after each attempt's copy (none while a save was being written), before it is checked.
inline bool copy_save(const std::filesystem::path &from, const std::filesystem::path &to, int attempts = 100,
                      std::chrono::milliseconds pause = std::chrono::milliseconds(20),
                      const std::function<void(int attempt)> &copied = {}) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::exists(to, ec) || !fs::is_directory(from, ec)) return false;
    fs::path partial = to;
    partial += ".copying";
    const auto discard = [&partial] {
        std::error_code ignored;
        fs::remove_all(partial, ignored);
    };
    discard(); // a copy cut short before
    fs::create_directories(partial.parent_path(), ec);
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt > 0) std::this_thread::sleep_for(pause);
        const std::optional<std::vector<SaveEntry>> before = save_entries(from);
        bool ok = before.has_value();
        if (ok) {
            discard();
            ok = fs::create_directory(partial, ec) && !ec;
        }
        for (const SaveEntry &e : before.value_or(std::vector<SaveEntry>())) {
            if (!ok || e.path.empty()) continue;
            if (e.folder) {
                fs::create_directories(partial / e.path, ec);
            } else {
                fs::copy_file(from / e.path, partial / e.path, ec);
            }
            ok = !ec;
        }
        if (copied) copied(attempt);
        // The copy is what `from` held throughout: the same list after, and every file of the copy of the size listed.
        if (ok && save_entries(from) == before) {
            for (const SaveEntry &e : *before) {
                if (e.folder || !ok) continue;
                ok = fs::file_size(partial / e.path, ec) == e.size && !ec;
            }
            if (ok) {
                fs::rename(partial, to, ec);
                if (!ec) return true;
                break; // `to` came meanwhile, or cannot be made
            }
        }
    }
    discard();
    return false;
}

class ProfileSaves {
public:
    // `root`: --profiles; `legacy`: --memstick, the console's save from before profiles.
    ProfileSaves(std::filesystem::path root, std::filesystem::path legacy) : root_(std::move(root)), legacy_(std::move(legacy)) {
        load();
    }

    [[nodiscard]] std::filesystem::path list_file() const { return root_ / "players.txt"; }
    // A profile's own folders: DIR/<profile>, its save folder DIR/<profile>/memstick.
    [[nodiscard]] std::filesystem::path home(const std::string &profile) const { return root_ / profile_folder(profile); }
    [[nodiscard]] std::filesystem::path fresh(const std::string &profile) const { return home(profile) / "memstick"; }

    // Where `profile` plays from, as far as it can be told without asking the player.
    struct Place {
        std::filesystem::path memstick;
        bool known{};  // players.txt says so
        bool legacy{}; // the console's save from before profiles
        // A new profile while others have saves: the player may start a new hunter in `memstick` or copy one of these.
        std::vector<std::string> copy_from;
    };
    // `first`: the player who started the program (player 1 with the controller it was started with).
    [[nodiscard]] Place place(const std::string &profile, bool first) const {
        Place p;
        if (const auto it = entries_.find(profile); it != entries_.end()) {
            p.memstick = it->second;
            p.known = true;
            return p;
        }
        p.memstick = fresh(profile);
        if (has_save(p.memstick)) return p; // (a folder without one: the player never got to choose)
        if (first && !legacy_.empty() && !claimed(legacy_)) {
            p.memstick = legacy_;
            p.legacy = true;
            return p;
        }
        for (const auto &[other, folder] : saves()) {
            if (other != profile) p.copy_from.push_back(other);
        }
        return p;
    }
    // Every profile that has a save, with its folder: those players.txt lists, and the console's save from before
    // profiles while nobody has claimed it (as "", the console's first player).
    [[nodiscard]] std::vector<std::pair<std::string, std::filesystem::path>> saves() const {
        std::vector<std::pair<std::string, std::filesystem::path>> out;
        for (const auto &[profile, folder] : entries_) {
            if (has_save(folder)) out.emplace_back(profile, folder);
        }
        if (!legacy_.empty() && !claimed(legacy_) && has_save(legacy_)) out.emplace_back(std::string(), legacy_);
        return out;
    }
    [[nodiscard]] std::filesystem::path folder_of(const std::string &profile) const {
        if (profile.empty()) return legacy_;
        const auto it = entries_.find(profile);
        return it != entries_.end() ? it->second : std::filesystem::path();
    }

    // `profile` plays from `memstick` from now on (players.txt is written at once). False when it cannot be written.
    bool assign(const std::string &profile, const std::filesystem::path &memstick) {
        entries_[profile] = memstick;
        return store();
    }

    // The name a profile was last seen with (DIR/<profile>/name.txt), to offer its save to others.
    [[nodiscard]] std::string name_of(const std::string &profile) const {
        std::ifstream in(home(profile) / "name.txt");
        std::string name;
        std::getline(in, name);
        return name;
    }
    void remember_name(const std::string &profile, const std::string &name) const {
        if (name.empty() || name == name_of(profile)) return;
        (void)replace_file(home(profile) / "name.txt", name + '\n');
    }

    // Reads players.txt again (another player may have changed it).
    void load() {
        entries_ = read(list_file());
        if (entries_.empty()) entries_ = read(spare_file());
    }
    [[nodiscard]] std::filesystem::path spare_file() const { return root_ / "players.txt.bak"; }
    [[nodiscard]] static bool same(const std::filesystem::path &a, const std::filesystem::path &b) {
        return std::filesystem::absolute(a).lexically_normal() == std::filesystem::absolute(b).lexically_normal();
    }

private:
    static std::map<std::string, std::filesystem::path> read(const std::filesystem::path &file) {
        std::map<std::string, std::filesystem::path> entries;
        std::ifstream in(file);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto eq = line.find('=');
            if (line.empty() || line.front() == '#' || eq == std::string::npos || eq == 0 || eq + 1 == line.size()) continue;
            entries[line.substr(0, eq)] = std::filesystem::path(line.substr(eq + 1));
        }
        return entries;
    }
    // Whether a profile in players.txt plays from `folder`.
    [[nodiscard]] bool claimed(const std::filesystem::path &folder) const {
        return std::any_of(entries_.begin(), entries_.end(), [&](const auto &e) { return same(e.second, folder); });
    }
    bool store() const {
        std::string text = "# Which player profile plays from which save folder (mhfu --profiles)\n";
        for (const auto &[profile, folder] : entries_) text += profile + '=' + folder.string() + '\n';
        if (!replace_file(list_file(), text)) return false;
        (void)replace_file(spare_file(), text);
        return true;
    }
    // Written whole next to `file` and renamed: a full disk leaves the file that is there as it was.
    static bool replace_file(const std::filesystem::path &file, const std::string &text) {
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        std::filesystem::path partial = file;
        partial += ".new";
        std::ofstream out(partial, std::ios::trunc);
        out << text;
        out.close(); // a text this short is still in the stream's buffer: a full disk shows only here
        if (!out) {
            std::filesystem::remove(partial, ec);
            return false;
        }
#ifndef _WIN32
        if (const int fd = ::open(partial.c_str(), O_WRONLY); fd >= 0) { // on the disk before it takes the old one's place
            (void)::fsync(fd);
            ::close(fd);
        }
#endif
        std::filesystem::rename(partial, file, ec);
        return !ec;
    }

    std::filesystem::path root_, legacy_;
    std::map<std::string, std::filesystem::path> entries_;
};

} // namespace mhf::mhfu
