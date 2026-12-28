// Setting a game up from the player's files, on images and archives made here: no game data.

#include "check.hpp"
#include "disc.hpp"
#include "files.hpp"
#include "hash.hpp"
#include "places.hpp"
#include "search.hpp"
#include "zip_builder.hpp"

#include <cerrno>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace mhf::psp::setup;
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
using mhf::test::add;
using mhf::test::Packed;
using mhf::test::zip;
using namespace std::chrono_literals;

namespace {

constexpr std::size_t kSector = 2048;

struct Folder {
    fs::path path;
    Folder() : path(fs::temp_directory_path() / ("mhf_console_setup_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        fs::create_directories(path);
    }
    ~Folder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void put(Bytes &b, std::size_t at, std::uint64_t v, std::size_t bytes) {
    for (std::size_t i = 0; i < bytes; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
}
Bytes bytes(const std::string &s) { return {s.begin(), s.end()}; }

// `old`: written an hour ago, so nothing takes it for a copy that is running.
void write(const fs::path &file, const Bytes &data, bool old = true) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    if (old) fs::last_write_time(file, fs::file_time_type::clock::now() - 1h);
}
std::size_t record(std::uint8_t *p, std::uint32_t lba, std::uint32_t size, bool folder, const std::string &name) {
    const std::size_t length = (33 + name.size() + 1) & ~std::size_t{1};
    p[0] = static_cast<std::uint8_t>(length);
    for (std::size_t i = 0; i < 4; ++i) {
        p[2 + i] = static_cast<std::uint8_t>(lba >> (8 * i));
        p[10 + i] = static_cast<std::uint8_t>(size >> (8 * i));
    }
    p[25] = folder ? 2 : 0;
    p[32] = static_cast<std::uint8_t>(name.size());
    std::memcpy(p + 33, name.data(), name.size());
    return length;
}

Bytes disc(const std::vector<std::pair<std::string, Bytes>> &files) {
    std::map<std::string, std::uint32_t> folders{{"", 20}};
    std::uint32_t next = 21;
    for (const auto &[path, content] : files) {
        for (std::size_t at = path.find('/', 1); at != std::string::npos; at = path.find('/', at + 1)) {
            if (folders.try_emplace(path.substr(0, at), next).second) ++next;
        }
    }
    Bytes image(next * kSector);
    std::map<std::string, std::size_t> used;
    const auto entry = [&](const std::string &path, std::uint32_t lba, std::uint32_t size, bool folder) {
        const std::size_t slash = path.rfind('/');
        const std::string parent = path.substr(0, slash);
        used[parent] += record(&image[folders[parent] * kSector + used[parent]], lba, size, folder, path.substr(slash + 1));
    };
    for (const auto &[path, lba] : folders) {
        if (!path.empty()) entry(path, lba, kSector, true);
    }
    for (const auto &[path, content] : files) {
        entry(path, static_cast<std::uint32_t>(image.size() / kSector), static_cast<std::uint32_t>(content.size()), false);
        image.insert(image.end(), content.begin(), content.end());
        image.resize((image.size() + kSector - 1) / kSector * kSector);
    }
    image[16 * kSector] = 1;
    std::memcpy(&image[16 * kSector + 1], "CD001", 5);
    put(image, 16 * kSector + 80, image.size() / kSector, 4);
    record(&image[16 * kSector + 156], 20, kSector, true, std::string(1, '\0'));
    return image;
}

Bytes sfo(const std::vector<std::pair<std::string, std::string>> &values) {
    Bytes index, keys, data;
    for (const auto &[key, value] : values) {
        add(index, keys.size(), 2);
        add(index, 0x0204, 2);
        add(index, value.size() + 1, 4);
        add(index, value.size() + 1, 4);
        add(index, data.size(), 4);
        add(keys, key + '\0');
        add(data, value + '\0');
    }
    Bytes out;
    add(out, std::string("\0PSF", 4));
    add(out, 0x101, 4);
    add(out, 20 + index.size(), 4);
    add(out, 20 + index.size() + keys.size(), 4);
    add(out, values.size(), 4);
    for (const Bytes *part : {&index, &keys, &data}) out.insert(out.end(), part->begin(), part->end());
    return out;
}

Bytes overlay(const std::string &name, std::uint32_t text, std::uint32_t data) {
    Bytes out(64 + text + data, static_cast<std::uint8_t>(name.back()));
    std::memset(out.data(), 0, 64);
    std::memcpy(out.data(), "MWo3", 4);
    put(out, 8, 0x09A5F300, 4);
    put(out, 12, text, 4);
    put(out, 16, data, 4);
    std::memcpy(&out[32], name.data(), name.size());
    return out;
}

// DATA.BIN as patches store it, not scrambled: a table of blocks, then the files.
Bytes data_bin(const std::vector<Bytes> &files) {
    Bytes out(kSector);
    std::size_t word = 0;
    for (const Bytes &f : files) {
        put(out, 4 * word++, out.size() / kSector, 4);
        out.insert(out.end(), f.begin(), f.end());
        out.resize((out.size() + kSector - 1) / kSector * kSector);
    }
    put(out, 4 * word, out.size() / kSector, 4);
    return out;
}

Bytes game(const std::string &id, const std::string &version, const std::vector<Bytes> &files = {bytes("x")}) {
    return disc({{"/PSP_GAME/PARAM.SFO", sfo({{"DISC_ID", id}, {"DISC_VERSION", version}})},
                 {"/PSP_GAME/SYSDIR/EBOOT.BIN", Bytes(5000, 7)},
                 {"/PSP_GAME/USRDIR/DATA.BIN", data_bin(files)}});
}

const DiscHit *hit_of(const Findings &found, const std::string &name) {
    for (const auto &d : found.discs) {
        if (d.file.filename() == name) return &d;
    }
    return nullptr;
}
const PackHit *pack_of(const Findings &found, const std::string &name) {
    for (const auto &p : found.packs) {
        if (p.path.filename() == name) return &p;
    }
    return nullptr;
}

const std::string kIni = "[options]\nhash = quick\n[hashes]\n000000000000000011111111 = a.png\n";

void test_discs() {
    Folder dir;
    const fs::path data = dir.path / "app", stick = dir.path / "usb";
    const Bytes us = game("ULUS10391", "1.01");
    write(data / "games" / "ULES01213" / "image.iso", game("ULES01213", "1.01"));
    write(stick / "My stuff" / "Pokke.ISO", us);
    write(stick / "wrong.iso", game("ULUS10084", "1.00"));
    write(stick / "old.iso", game("ULUS10391", "1.00"));
    write(stick / "half.iso", Bytes(us.begin(), us.end() - 4 * static_cast<std::ptrdiff_t>(kSector)));
    write(stick / "stub.iso", Bytes(us.begin(), us.begin() + 9000));
    write(stick / "packed.iso", bytes("CISO and more"));
    write(stick / "text.iso", Bytes(50000, 'a'));
    write(stick / "inside.zip", zip({{"game/disc.iso", "x"}}));
    write(stick / "film.iso", disc({{"/VIDEO/a.vob", bytes("x")}}));
    write(stick / "._Pokke.ISO", Bytes(4096, 0));
    write(stick / "a" / "b" / "c" / "deep.iso", us);

    Search search;
    const std::vector<Place> places{{data, 2}, {data / "games", 1}, {stick, 1, Medium::usb}, {dir.path / "no such drive", 3, Medium::usb}};
    const Findings found = search.look(places);
    MHF_CHECK(!found.cut_short);
    MHF_CHECK(found.discs.size() == 9); // the overlapping place counts once, the film disc and the Mac's file not at all
    MHF_CHECK(found.discs.size() > 1 && found.discs[0].state == DiscState::ready && found.discs[1].state == DiscState::ready);
    MHF_CHECK(found.discs[0].file.filename() == "image.iso"); // the console's own drive before USB
    const DiscHit *hit = hit_of(found, "Pokke.ISO");
    MHF_CHECK(hit != nullptr && hit->state == DiscState::ready && hit->disc_id == "ULUS10391" && hit->must_be_copied() && hit->release != nullptr);
    hit = hit_of(found, "image.iso");
    MHF_CHECK(hit != nullptr && hit->state == DiscState::ready && !hit->must_be_copied() && hit->release->market == "EU");
    const std::vector<std::pair<std::string, std::pair<DiscState, SetupErrorCode>>> wanted{
        {"wrong.iso", {DiscState::other_game, SetupErrorCode::other_game}},
        {"old.iso", {DiscState::other_version, SetupErrorCode::other_version}},
        {"half.iso", {DiscState::incomplete, SetupErrorCode::disc_incomplete}},
        {"stub.iso", {DiscState::incomplete, SetupErrorCode::disc_incomplete}},
        {"packed.iso", {DiscState::compressed, SetupErrorCode::disc_compressed}},
        {"text.iso", {DiscState::unreadable, SetupErrorCode::disc_unreadable}},
        {"inside.zip", {DiscState::archived, SetupErrorCode::disc_archived}}};
    for (const auto &[name, state] : wanted) {
        hit = hit_of(found, name);
        MHF_CHECK(hit != nullptr && hit->state == state.first);
        if (hit == nullptr) continue;
        const SetupError error = explain(*hit);
        MHF_CHECK(error.code == state.second && !error.what.empty() && !error.todo.empty());
        PreparedDisc out;
        if (state.first != DiscState::archived) MHF_CHECK(prepare_disc(hit->file, out).code == state.second);
    }
    MHF_CHECK(search.look({{stick, 3}}).discs.size() == 9); // one folder further down

    // An image without the firmware update at its end, which people take out.
    Bytes cut = disc({{"/PSP_GAME/PARAM.SFO", sfo({{"DISC_ID", "ULUS10391"}, {"DISC_VERSION", "1.01"}})},
                      {"/PSP_GAME/SYSDIR/UPDATE/DATA.BIN", Bytes(3 * kSector, 1)}});
    cut.resize(cut.size() - 3 * kSector);
    write(dir.path / "cut" / "cut.iso", cut);
    DiscHit one;
    MHF_CHECK(search.disc_at(dir.path / "cut" / "cut.iso", one) && one.state == DiscState::ready);
    MHF_CHECK(!search.disc_at(dir.path / "cut" / "gone.iso", one));

    // Limits: it ends, and says so.
    const Findings few = search.look(places, {3, 2000, 2000ms}, nullptr);
    MHF_CHECK(few.cut_short && few.looked_at <= 4);
    MHF_CHECK(problem_of(search.look(places, {0, 2000, 2000ms}), true).code == SetupErrorCode::search_cut_short);
    const std::atomic<bool> stop{true};
    MHF_CHECK(search.look(places, {}, &stop).cut_short);

    // Which of several things to tell: nothing while one is ready, and another game's image only at the very end.
    MHF_CHECK(!problem_of(found, false));
    Findings some;
    some.discs.push_back(*hit_of(found, "wrong.iso"));
    MHF_CHECK(!problem_of(some, true) && problem_of(some, false).code == SetupErrorCode::other_game);
    some.discs.push_back(*hit_of(found, "half.iso"));
    MHF_CHECK(problem_of(some, true).code == SetupErrorCode::disc_incomplete);
    some.discs[1].state = DiscState::copying;
    MHF_CHECK(!problem_of(some, false));

    // The right disc whose program is not the disc's.
    PreparedDisc out;
    MHF_CHECK(prepare_disc(stick / "My stuff" / "Pokke.ISO", out).code == SetupErrorCode::disc_changed);
    MHF_CHECK(prepare_disc(stick / "gone.iso", out).code == SetupErrorCode::disc_gone);
}

void test_copy_running() {
    Folder dir;
    const fs::path file = dir.path / "game.iso";
    const Bytes whole = game("ULUS10391", "1.01");
    const auto start = std::chrono::steady_clock::now();
    const std::vector<Place> places{{dir.path, 0}};
    Search search;
    const auto state = [&](std::chrono::seconds after) {
        const Findings found = search.look(places, {}, nullptr, start + after);
        MHF_CHECK(found.discs.size() == 1);
        return found.discs.empty() ? DiscState::unreadable : found.discs[0].state;
    };
    write(file, {}, false);
    MHF_CHECK(state(0s) == DiscState::copying);
    write(file, Bytes(whole.begin(), whole.begin() + 40000), false);
    MHF_CHECK(state(2s) == DiscState::copying);
    write(file, Bytes(whole.begin(), whole.end() - 100), false);
    MHF_CHECK(state(4s) == DiscState::copying);
    MHF_CHECK(state(20s) == DiscState::copying);
    MHF_CHECK(state(40s) == DiscState::incomplete); // it has not grown for half a minute
    write(file, whole, false);
    MHF_CHECK(state(42s) == DiscState::copying); // whole, but written this moment
    MHF_CHECK(state(44s) == DiscState::ready);
    // Its room set aside first, the content still to come.
    write(file, Bytes(whole.size(), 0), false);
    MHF_CHECK(state(46s) == DiscState::copying);
}

void test_overlays() {
    Folder dir;
    const std::vector<Bytes> files{bytes("no overlay"), overlay("one.ovl", 100, 20), overlay("two.ovl", 200, 0), overlay("big.ovl", 64, 8)};
    write(dir.path / "a.iso", game("ULUS10391", "1.01", files));
    mhf::launcher::Sha1 sha;
    sha.update(files[1].data(), 164);
    sha.update(files[2].data(), 264);
    const auto digest = sha.finish();
    Release release = *release_of("ULUS10391");
    release.overlay_files = "0-1 2"; // the third is not one the release records
    release.overlays_sha1 = mhf::launcher::to_hex(digest.data(), digest.size());
    const PreparedDisc prepared{&release, Bytes(300, 1)};

    std::vector<mhf::mhfu::ExtractedOverlay> got;
    std::uint64_t last = 0, total = 0;
    std::atomic<bool> stop{false};
    Control control;
    control.stop = &stop;
    control.report = [&](const SetupProgress &p) {
        MHF_CHECK(p.step == SetupStep::extract && p.done >= last);
        last = p.done;
        total = p.total;
    };
    const auto keep = [&](mhf::mhfu::ExtractedOverlay &&o) {
        got.push_back(std::move(o));
        return true;
    };
    MHF_CHECK(!extract_disc(dir.path / "a.iso", prepared, keep, control));
    MHF_CHECK(got.size() == 3 && last == 4 && total == 4);
    if (got.size() == 3) {
        MHF_CHECK(got[0].bytes == files[1] && got[0].file_id == 1 && got[1].bytes == files[2]);
        MHF_CHECK(std::string(got[2].header.name) == "big.ovl" && got[2].header.load_address == 0x09A5F300);
    }
    release.overlays_sha1[0] = release.overlays_sha1[0] == '0' ? '1' : '0';
    MHF_CHECK(extract_disc(dir.path / "a.iso", prepared, keep).code == SetupErrorCode::disc_changed);
    last = 0;
    const auto stop_it = [&](mhf::mhfu::ExtractedOverlay &&) {
        stop = true;
        return true;
    };
    MHF_CHECK(extract_disc(dir.path / "a.iso", prepared, stop_it, control).code == SetupErrorCode::stopped);
    MHF_CHECK(extract_disc(dir.path / "a.iso", prepared, [](auto &&) { return false; }).code == SetupErrorCode::write_failed);
    MHF_CHECK(extract_disc(dir.path / "none.iso", prepared, keep).code == SetupErrorCode::disc_gone);

    // The executable: written once, never half.
    const fs::path exe = dir.path / "games" / "ULUS10391" / "executable.elf";
    MHF_CHECK(!keep_executable(prepared, exe) && fs::file_size(exe) == 300);
    fs::last_write_time(exe, fs::file_time_type::clock::now() - 1h);
    const auto written = fs::last_write_time(exe);
    MHF_CHECK(!keep_executable(prepared, exe) && fs::last_write_time(exe) == written);
    MHF_CHECK(!fs::exists(exe.parent_path() / "executable.elf.part"));
}

void test_places() {
    Folder dir;
    const fs::path data = dir.path / "data", usb = dir.path / "usb0", app = data / "mhforever";
    const Bytes us = game("ULUS10391", "1.01");
    write(app / "games" / "ULUS10391" / "image.iso", us);
    write(usb / "PSP" / "GAME" / "a.iso", us);
    write(usb / "1" / "2" / "3" / "4" / "far.iso", us);          // four folders down: found
    write(usb / "1" / "2" / "3" / "4" / "5" / "farther.iso", us); // not
    write(data / "homebrew" / "PPSA00001" / "eboot.bin", bytes("x"));
    write(data / "homebrew" / "PPSA00001" / "x.iso", us);
    write(data / "homebrew" / "PPSA00001" / "more" / "y.iso", us);
    write(data / "sce_stuff" / "z.iso", us);
    const Layout layout{app, dir.path / "app0" / "GameData", {{data, Medium::internal}, {usb, Medium::usb}}};
    Search search;
    const auto names = [&](bool wide) {
        std::string all;
        for (const auto &d : search.look(usual_places(layout, wide)).discs) all += shown(d.file.filename()) + " ";
        return all;
    };
    MHF_CHECK(names(false) == "image.iso a.iso ");
    MHF_CHECK(names(true) == "image.iso a.iso far.iso ");

    // A folder with very many files comes after the others as deep in, whatever its name, and is looked into all the same.
    const fs::path drive = dir.path / "full";
    for (int i = 0; i < 60; ++i) write(drive / "aaa" / ("f" + std::to_string(i)), bytes("x"));
    write(drive / "aaa" / "in_large.iso", us);
    write(drive / "zzz" / "small.iso", us);
    write(drive / "zzz" / "more" / "deep.iso", us);
    const std::vector<Place> full{{drive, 4, Medium::internal, true}};
    const auto order = [&](const SearchLimits &limits) {
        const Findings found = search.look(full, limits);
        std::string all = found.cut_short ? "cut: " : "";
        for (const auto &d : found.discs) all += shown(d.file.filename()) + " ";
        return all;
    };
    MHF_CHECK(order({1000, 20, 6000ms}) == "small.iso in_large.iso deep.iso ");
    MHF_CHECK(order({40, 20, 6000ms}) == "cut: small.iso ");
    MHF_CHECK(copied_image(app, "ULUS10391") == app / "games" / "ULUS10391" / "image.iso");
}

void test_packs() {
    Folder dir;
    const fs::path at = dir.path;
    write(at / "TEXTURES" / "ULUS10391" / "textures.ini", bytes(kIni));
    write(at / "TEXTURES" / "ULUS10391" / "ui" / "a.png", bytes("png"));
    write(at / "TEXTURES" / "ULJM05800" / "textures.ini", bytes(kIni));
    write(at / "plain" / "textures.ini", bytes(kIni + "[games]\nULES01213 = true\n"));
    write(at / "other" / "textures.ini", bytes("[video]\nsize=2\n"));
    for (const char *folder : {"plain", "TEXTURES/ULUS10391", "TEXTURES/ULJM05800"}) {
        fs::last_write_time(at / folder, fs::file_time_type::clock::now() - 1h);
    }
    const std::vector<Packed> pack{{"repo-master/README.md", "hello"},
                                   {"repo-master/ULUS10391/", ""},
                                   {"repo-master/ULUS10391\\textures.ini", kIni},
                                   {"repo-master/ULUS10391/a.png", "p", 0}};
    write(at / "pack.zip", zip(pack));
    write(at / "large.zip", zip(pack, true));
    Bytes half = zip(pack);
    half.resize(half.size() - 30);
    write(at / "half.zip", half); // no word of what it was to be: none of our business
    write(at / "my textures.zip", half);
    fs::last_write_time(at / "my textures.zip", fs::file_time_type::clock::now() - 1h);
    write(at / "HD textures.zip", half); // still being copied
    fs::last_write_time(at / "HD textures.zip", fs::file_time_type::clock::now());
    auto locked = pack;
    for (Packed &p : locked) p.flags = 1;
    write(at / "locked.zip", zip(locked));
    write(at / "third.zip", zip({{"MAIN/textures_EU.ini", kIni + "[games]\nULES01213 = true\n"}, {"MAIN/a.png", "x"}}));
    write(at / "notes.zip", zip({{"textures.ini", "[video]\n"}}));
    write(at / "photos.zip", zip({{"a.jpg", "x"}}));

    Search search;
    const Findings found = search.look({{at, 2}});
    MHF_CHECK(found.packs.size() == 9 && found.discs.empty());
    const PackHit *hit = pack_of(found, "plain");
    MHF_CHECK(hit != nullptr && !hit->zipped && hit->names("ULES01213") && !hit->copying && !explain(*hit));
    for (const char *name : {"pack.zip", "large.zip"}) {
        hit = pack_of(found, name);
        MHF_CHECK(hit != nullptr && hit->zipped && !hit->copying && hit->names("ULUS10391"));
        MHF_CHECK(hit != nullptr && !explain(*hit) && best_pack({*hit}, "ULUS10391") != nullptr);
    }
    hit = pack_of(found, "third.zip"); // which release: only its ini says so
    MHF_CHECK(hit != nullptr && hit->names("ULES01213") && !explain(*hit));
    hit = pack_of(found, "locked.zip");
    MHF_CHECK(hit != nullptr && explain(*hit).code == SetupErrorCode::pack_unsupported && best_pack({*hit}, "ULUS10391") == nullptr);
    hit = pack_of(found, "my textures.zip");
    MHF_CHECK(hit != nullptr && explain(*hit).code == SetupErrorCode::pack_unreadable && best_pack({*hit}, "ULUS10391") == nullptr);
    hit = pack_of(found, "HD textures.zip");
    MHF_CHECK(hit != nullptr && hit->copying && !explain(*hit) && best_pack({*hit}, "ULUS10391") == nullptr);
    MHF_CHECK(best_pack(found.packs, "ULUS10391")->path.filename() == "ULUS10391");
    MHF_CHECK(best_pack(found.packs, "ULES01213")->path.filename() == "plain");
}

void test_files() {
    Folder dir;
    const Bytes content(9u << 20, 3);
    write(dir.path / "usb" / "game.iso", content);
    const fs::path to = dir.path / "app" / "games" / "ULUS10391" / "image.iso";
    MHF_CHECK(!copy_whole(dir.path / "usb" / "game.iso", to, {}) && fs::file_size(to) == content.size());
    MHF_CHECK(!copy_whole(to, to, {}) && fs::file_size(to) == content.size()); // onto itself: left alone
    std::atomic<bool> stop{false};
    Control control;
    control.stop = &stop;
    control.report = [&](const SetupProgress &) { stop = true; };
    MHF_CHECK(copy_whole(dir.path / "usb" / "game.iso", dir.path / "b.iso", control).code == SetupErrorCode::stopped);
    MHF_CHECK(!fs::exists(dir.path / "b.iso") && !fs::exists(dir.path / "b.iso.part"));
    MHF_CHECK(copy_whole(dir.path / "gone.iso", dir.path / "b.iso", {}).code == SetupErrorCode::disc_gone);

    // A drive that is full whatever the system said before: told as that, with nothing left and the original as it was.
    MHF_CHECK(write_error(ENOSPC, to).code == SetupErrorCode::no_space);
#ifdef EDQUOT
    MHF_CHECK(write_error(EDQUOT, to).code == SetupErrorCode::no_space);
#endif
    MHF_CHECK(write_error(EIO, to).code == SetupErrorCode::write_failed && write_error(EROFS, to).code == SetupErrorCode::write_failed);
    if (fs::exists("/dev/full")) { // Linux: every write to it fails with ENOSPC
        const fs::path image = dir.path / "usb" / "game.iso", full = dir.path / "full.iso", part = dir.path / "full.iso.part";
        fs::create_symlink("/dev/full", part);
        MHF_CHECK(copy_whole(image, full, {}).code == SetupErrorCode::no_space);
        MHF_CHECK(!fs::exists(fs::symlink_status(part)) && !fs::exists(full) && fs::file_size(image) == content.size());
        fs::create_symlink("/dev/full", part);
        MHF_CHECK(write_whole(full, content).code == SetupErrorCode::no_space); // may only fail when it is closed
        MHF_CHECK(!fs::exists(fs::symlink_status(part)) && !fs::exists(full));
    }
    MHF_CHECK(check_space(dir.path, 1ull << 60).code == SetupErrorCode::no_space);

    Remembered r;
    r.values["disc"] = shown(dir.path / u8"Spiele \u00fc" / "game.iso");
    r.values["pack.ULUS10391"] = "/mnt/usb0/pack.zip";
    MHF_CHECK(r.save(dir.path / "app" / "found.txt") && Remembered::load(dir.path / "app" / "found.txt").values == r.values);
    MHF_CHECK(Remembered::load(dir.path / "none.txt").values.empty());

    // The quick start knows the image by its path, size and time.
    using State = KnownDisc::State;
    MHF_CHECK(known_disc({}).state == State::none);
    MHF_CHECK(remember_disc(r, to, "ULUS10391") && r.save(dir.path / "found.txt"));
    r = Remembered::load(dir.path / "found.txt");
    MHF_CHECK(known_disc(r).state == State::same && known_disc(r).file == to && known_disc(r).disc_id == "ULUS10391");
    fs::last_write_time(to, fs::file_time_type::clock::now() - 2h);
    MHF_CHECK(known_disc(r).state == State::changed);
    fs::remove(to);
    MHF_CHECK(known_disc(r).state == State::gone);
}

} // namespace

int main() {
    test_discs();
    test_copy_running();
    test_overlays();
    test_places();
    test_packs();
    test_files();
    for (const SetupErrorCode code : kSetupErrorCodes) MHF_CHECK(code != SetupErrorCode::none && *name_of(code) != 0);
    for (const SetupStep step : kSetupSteps) MHF_CHECK(*name_of(step) != 0);
    return mhf::test::finish("console_setup");
}
