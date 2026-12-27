// Saves per player profile (games/mhfu/host/profiles.hpp), in folders of a temporary directory. No game data: a "save"
// is a file in PSP/SAVEDATA.

#include "check.hpp"
#include "profiles.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <system_error>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

using namespace mhf::mhfu;
namespace fs = std::filesystem;

namespace {

void make_save(const fs::path &memstick, const std::string &text) {
    fs::create_directories(memstick / "PSP" / "SAVEDATA" / "GAME");
    std::ofstream(memstick / "PSP" / "SAVEDATA" / "GAME" / "DATA.BIN") << text;
}

std::string read_save(const fs::path &memstick) {
    std::ifstream in(memstick / "PSP" / "SAVEDATA" / "GAME" / "DATA.BIN");
    std::string text;
    std::getline(in, text);
    return text;
}

void names_and_macs() {
    MHF_CHECK(profile_folder("user-268435457") == "user-268435457");
    MHF_CHECK(profile_folder("guest") == "guest");
    MHF_CHECK(profile_folder("../x/y") == "___x_y");
    const auto a = profile_mac("user-1"), b = profile_mac("user-2");
    MHF_CHECK(a == profile_mac("user-1")); // the same every time
    MHF_CHECK(a != b);
    MHF_CHECK(a[0] == 0x02 && b[0] == 0x02); // locally administered, unicast
    MHF_CHECK(profile_mac("guest") != profile_mac("guest-2"));
}

void copies(const fs::path &dir) {
    const fs::path from = dir / "from", to = dir / "to" / "memstick";
    MHF_CHECK(!has_save(from));
    make_save(from, "hunter A");
    MHF_CHECK(has_save(from));
    MHF_CHECK(copy_save(from, to));
    MHF_CHECK(read_save(to) == "hunter A");
    MHF_CHECK(read_save(from) == "hunter A");
    // Never over a save that is there.
    make_save(dir / "other", "hunter B");
    MHF_CHECK(!copy_save(dir / "other", to));
    MHF_CHECK(read_save(to) == "hunter A");
    // Nothing to copy: nothing left behind.
    MHF_CHECK(!copy_save(dir / "missing", dir / "new"));
    MHF_CHECK(!fs::exists(dir / "new") && !fs::exists(dir / "new.copying"));
}

// A save written while it is copied (its player saving, as the runtime does it: a staging folder, then each file renamed
// into place): the copy is whole and of one save, never of half of one.
void copies_while_saving(const fs::path &dir) {
    const fs::path from = dir / "from";
    make_save(from, "hunter A");

    // The save changes while the first copy is made: that copy is thrown away, the next one has the new save.
    int calls = 0;
    MHF_CHECK(copy_save(from, dir / "to1", 10, std::chrono::milliseconds(1), [&](int attempt) {
        ++calls;
        if (attempt == 0) make_save(from, "hunter A, saved again");
    }));
    MHF_CHECK(calls == 2 && read_save(dir / "to1") == "hunter A, saved again");

    // A save being written (its staging folder is there): no copy until it is done; if it never is, none at all.
    fs::create_directories(from / "PSP" / "SAVEDATA" / "GAME" / ".mhf-write-0.tmp");
    MHF_CHECK(!copy_save(from, dir / "to2", 3, std::chrono::milliseconds(1)));
    MHF_CHECK(!fs::exists(dir / "to2") && !fs::exists(dir / "to2.copying"));
    calls = 0;
    MHF_CHECK(copy_save(from, dir / "to2", 10, std::chrono::milliseconds(1), [&](int) {
        if (++calls == 1) fs::remove(from / "PSP" / "SAVEDATA" / "GAME" / ".mhf-write-0.tmp");
    }));
    MHF_CHECK(read_save(dir / "to2") == "hunter A, saved again");
    MHF_CHECK(!fs::exists(dir / "to2" / "PSP" / "SAVEDATA" / "GAME" / ".mhf-write-0.tmp"));

    // One left by a save cut short long ago is no part of it, and in nobody's way.
    const fs::path stale = from / "PSP" / "SAVEDATA" / "GAME" / ".mhf-write-7.tmp";
    fs::create_directories(stale);
    std::ofstream(stale / "data") << "half";
    fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(1));
    MHF_CHECK(copy_save(from, dir / "to4", 2, std::chrono::milliseconds(1)));
    MHF_CHECK(read_save(dir / "to4") == "hunter A, saved again");
    MHF_CHECK(!fs::exists(dir / "to4" / "PSP" / "SAVEDATA" / "GAME" / ".mhf-write-7.tmp"));
    fs::remove_all(stale);

    // A save that changes during every copy: no copy, nothing left behind, the save untouched.
    MHF_CHECK(!copy_save(from, dir / "to3", 4, std::chrono::milliseconds(1),
                         [&](int attempt) { make_save(from, "hunter A #" + std::to_string(attempt)); }));
    MHF_CHECK(!fs::exists(dir / "to3") && !fs::exists(dir / "to3.copying"));
    MHF_CHECK(read_save(from) == "hunter A #3");

    // A player saving over and over (the same sizes each time) while others copy: every copy is one whole save.
    const fs::path game = from / "PSP" / "SAVEDATA" / "GAME";
    const auto generation = [](int g) {
        std::string s = std::to_string(g);
        return std::string(8 - s.size(), '0') + s;
    };
    std::ofstream(game / "PARAM.SFO") << generation(0);
    std::ofstream(game / "DATA.BIN") << generation(0);
    std::atomic<bool> stop{false};
    std::atomic<int> saves{0};
    std::thread saver([&] {
        for (int g = 1; !stop.load(); ++g) {
            const fs::path staging = game / ".mhf-write-1.tmp";
            fs::create_directory(staging);
            std::ofstream(staging / "sfo") << generation(g);
            std::ofstream(staging / "data") << generation(g);
            fs::rename(staging / "sfo", game / "PARAM.SFO");
            std::this_thread::sleep_for(std::chrono::microseconds(200)); // between the two files, as a save may be
            fs::rename(staging / "data", game / "DATA.BIN");
            fs::remove_all(staging);
            saves.fetch_add(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    int whole = 0;
    for (int i = 0; i < 40; ++i) {
        const fs::path to = dir / ("busy" + std::to_string(i));
        if (!copy_save(from, to, 200, std::chrono::milliseconds(1))) continue;
        ++whole;
        std::string sfo, data;
        std::ifstream(to / "PSP" / "SAVEDATA" / "GAME" / "PARAM.SFO") >> sfo;
        std::ifstream(to / "PSP" / "SAVEDATA" / "GAME" / "DATA.BIN") >> data;
        MHF_CHECK(sfo == data && sfo.size() == 8);
        MHF_CHECK(!fs::exists(to / "PSP" / "SAVEDATA" / "GAME" / ".mhf-write-1.tmp"));
    }
    stop = true;
    saver.join();
    MHF_CHECK(whole > 0 && saves.load() > 0);
}

void places(const fs::path &dir) {
    const fs::path root = dir / "users", legacy = dir / "memstick";
    make_save(legacy, "owner's hunter");

    // The player who starts the program first keeps the console's save from before profiles.
    {
        ProfileSaves saves(root, legacy);
        const ProfileSaves::Place p = saves.place("user-1", true);
        MHF_CHECK(p.memstick == legacy && p.legacy && !p.known && p.copy_from.empty());
        MHF_CHECK(saves.assign("user-1", p.memstick));
        saves.remember_name("user-1", "Alex");
    }
    {
        std::ifstream in(root / "players.txt");
        std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        MHF_CHECK(all.find("user-1=" + legacy.string() + "\n") != std::string::npos);
    }
    ProfileSaves saves(root, legacy);
    {
        const ProfileSaves::Place p = saves.place("user-1", false); // from players.txt, whichever seat
        MHF_CHECK(p.known && p.memstick == legacy);
        MHF_CHECK(saves.name_of("user-1") == "Alex");
    }
    // Another player, new: a folder of their own, and the others' saves to copy if they like.
    {
        const ProfileSaves::Place p = saves.place("user-2", false);
        MHF_CHECK(!p.known && !p.legacy && p.memstick == root / "user-2" / "memstick");
        MHF_CHECK(p.copy_from.size() == 1 && p.copy_from.front() == "user-1");
        MHF_CHECK(saves.folder_of("user-1") == legacy);
    }
    // Starting the program does not take a save another profile has claimed.
    {
        const ProfileSaves::Place p = saves.place("user-3", true);
        MHF_CHECK(!p.legacy && p.memstick == root / "user-3" / "memstick" && p.copy_from.size() == 1);
    }
    // A folder without a save (the program ended before the choice): asked again.
    {
        fs::create_directories(root / "user-5" / "memstick");
        MHF_CHECK(saves.place("user-5", false).copy_from.size() == 1);
    }
    // players.txt empty after a power cut: the list is still known, and nobody gets the first player's save.
    {
        const auto text = [&] {
            std::ifstream in(root / "players.txt");
            return std::string(std::istreambuf_iterator<char>(in), {});
        }();
        std::ofstream(root / "players.txt", std::ios::trunc).close();
        ProfileSaves again(root, legacy);
        MHF_CHECK(again.folder_of("user-1") == legacy);
        MHF_CHECK(!again.place("user-6", true).legacy);
        std::ofstream(root / "players.txt") << text;
    }
    // A profile whose folder is there (players.txt lost) plays from it, without asking.
    {
        make_save(root / "user-4" / "memstick", "hunter 4");
        const ProfileSaves::Place p = saves.place("user-4", false);
        MHF_CHECK(p.memstick == root / "user-4" / "memstick" && p.copy_from.empty() && !p.legacy);
    }
    // players.txt as people may leave it: comments, blank and broken lines are skipped.
    {
        std::ofstream(root / "players.txt", std::ios::app) << "\n# a note\n=nothing\nbroken\nguest=" << (dir / "g").string() << "\r\n";
        saves.load();
        MHF_CHECK(saves.folder_of("guest") == dir / "g");
        MHF_CHECK(saves.folder_of("user-1") == legacy);
        MHF_CHECK(saves.folder_of("broken").empty());
    }
}

// The console's save while no profile has claimed it: a player who did not start the program may copy it.
void unclaimed(const fs::path &dir) {
    const fs::path root = dir / "users2", legacy = dir / "memstick2";
    make_save(legacy, "first hunter");
    ProfileSaves saves(root, legacy);
    const ProfileSaves::Place p = saves.place("guest", false);
    MHF_CHECK(!p.legacy && p.memstick == root / "guest" / "memstick");
    MHF_CHECK(p.copy_from.size() == 1 && p.copy_from.front().empty());
    MHF_CHECK(saves.folder_of("") == legacy);
    MHF_CHECK(copy_save(saves.folder_of(""), p.memstick));
    MHF_CHECK(read_save(p.memstick) == "first hunter");
    MHF_CHECK(saves.assign("guest", p.memstick));
    // Then the player who starts the program still gets it.
    MHF_CHECK(saves.place("user-9", true).legacy);

    // No save anywhere: the first player plays from the console's folder, another one starts a new hunter.
    ProfileSaves empty(dir / "users3", dir / "memstick3");
    MHF_CHECK(empty.place("user-1", true).legacy);
    MHF_CHECK(empty.place("user-2", false).copy_from.empty());
}

#ifndef _WIN32
// The disk is full while players.txt is written (a limit on the size of files stands in for it): assign() says so and the
// list there stays as it was. It is so short that all of it fits a stream's buffer: only closing the file tells.
void full_disk(const fs::path &dir) {
    ProfileSaves saves(dir / "users", {});
    MHF_CHECK(saves.assign("user-1", dir / "one"));
    const auto text = [&] {
        std::ifstream in(saves.list_file());
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string before = text();
    MHF_CHECK(before.find("user-1=") != std::string::npos);
    saves.remember_name("user-1", "Alice");
    MHF_CHECK(saves.name_of("user-1") == "Alice");
    rlimit limit{};
    MHF_CHECK(getrlimit(RLIMIT_FSIZE, &limit) == 0);
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    const rlimit none{0, limit.rlim_max};
    MHF_CHECK(setrlimit(RLIMIT_FSIZE, &none) == 0);
    const bool assigned = saves.assign("user-2", dir / "two");
    saves.remember_name("user-1", "Bob");
    MHF_CHECK(setrlimit(RLIMIT_FSIZE, &limit) == 0);
    std::signal(SIGXFSZ, handler);
    MHF_CHECK(!assigned);
    MHF_CHECK(text() == before);
    MHF_CHECK(saves.name_of("user-1") == "Alice");
    MHF_CHECK(saves.assign("user-2", dir / "two")); // with room again
    MHF_CHECK(text().find("user-2=") != std::string::npos);
    saves.remember_name("user-1", "Bob");
    MHF_CHECK(saves.name_of("user-1") == "Bob");
}
#endif

} // namespace

int main() {
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / ("mhfu_profiles_test_" + std::to_string(std::random_device{}()));
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    names_and_macs();
    copies(dir / "copies");
    copies_while_saving(dir / "busy");
    places(dir / "places");
    unclaimed(dir / "unclaimed");
#ifndef _WIN32
    full_disk(dir / "full");
#endif
    fs::remove_all(dir, ec);
    return mhf::test::finish("mhfu_profiles");
}
