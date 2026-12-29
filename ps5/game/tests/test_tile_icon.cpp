// SPDX-License-Identifier: GPL-3.0-or-later
// The game's original icon (tile_icon.hpp) from a texture pack with painted pictures, in several sizes, as a folder and as a ZIP file;
// what makes it say no; made once and kept. MHF_TILE_ICON_PACK / MHF_TILE_ICON_OUT: a real pack's icon, to look at.
// Then its way to the tile (tile_refresh.hpp), with a made-up ShadowMountPlus and payload loader, and the real helper
// (the program named by the first argument, tile/tile_helper.c): "the console" is a folder.
#include "tile_icon.hpp"
#include "tile_refresh.hpp"
#include "zip_builder.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace {
int failures = 0;
#define EXPECT(x) ((x) ? void() : (void)(++failures, std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x)))

namespace fs = std::filesystem;

std::string read(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void write(const fs::path &file, const std::string &text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

using mhf::psp::textures::Image;

// A painting: `colour(x, y)`, both 0..1, gives red, green and blue.
Image paint(int w, int h, const std::function<std::uint32_t(double, double)> &colour) {
    Image p;
    p.width = static_cast<std::uint32_t>(w), p.height = static_cast<std::uint32_t>(h);
    p.levels.emplace_back();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::uint32_t c = colour((x + 0.5) / w, (y + 0.5) / h);
            for (const int shift : {16, 8, 0}) p.levels[0].push_back(static_cast<std::uint8_t>(c >> shift));
            p.levels[0].push_back(255);
        }
    }
    return p;
}
int high(int wide) { return (wide * 1161 + 1024) / 2048; }
// Behind the menus: green, with a red strip left of the square that is used and a blue one at its left edge.
Image behind(int wide) {
    return paint(wide, high(wide), [](double x, double) { return x < 0.115 ? 0xff0000u : x < 0.16 ? 0x0000ffu : 0x20a020u; });
}
// The title: a grey sky, a small black bird in a corner, and a black sign with a gold field that reaches its edge and a grey one inside.
// `big`: the sign's part of the picture's width; it is 0.6 of its height.
Image sign(int wide, double big = 0.6) {
    return paint(wide, high(wide), [big](double x, double y) {
        if (x < 0.05 && y < 0.05 && x > 0.02 && y > 0.02) return 0x000000u;
        const double dx = std::fabs(x - 0.5) / (big / 2), dy = std::fabs(y - 0.5) / 0.3;
        if (big <= 0.0 || dx > 1.0 || dy > 1.0) return 0x8090a0u;
        if (dy < 0.3) return 0xe0a010u; // from edge to edge: nothing dark stops the filling here
        return dy > 0.6 && dy < 0.8 && dx < 0.5 ? 0x8090a0u : 0x000000u;
    });
}
const std::string kIni = "[options]\nversion = 1\nhash = quick\n[hashes]\n0000000000000000d936989c = Menu/wall.png\n091df700870577100411de78 = first.png\n";
void write_picture(const fs::path &file, const Image &p) {
    fs::create_directories(file.parent_path());
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(p.width) * p.height);
    std::memcpy(pixels.data(), p.levels[0].data(), p.levels[0].size());
    EXPECT(mhf::psp::textures::write_png(file, p.width, p.height, pixels.data()));
}
void paint_pack(const fs::path &folder, int wide, double big = 0.6) {
    write(folder / "textures.ini", kIni);
    write_picture(folder / "Menu/wall.png", behind(wide)), write_picture(folder / "first.png", sign(wide, big));
}

// Takes one connection after the other on a port of its own; `serve` gets each.
class Server {
public:
    explicit Server(std::function<void(int)> serve) : fd_(socket(AF_INET, SOCK_STREAM, 0)) {
        sockaddr_in at{};
        at.sin_family = AF_INET, at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof at;
        EXPECT(bind(fd_, reinterpret_cast<sockaddr *>(&at), sizeof at) == 0 && listen(fd_, 8) == 0 && getsockname(fd_, reinterpret_cast<sockaddr *>(&at), &size) == 0);
        port = ntohs(at.sin_port);
        thread_ = std::thread([this, serve] {
            for (int c; (c = accept(fd_, nullptr, nullptr)) >= 0; close(c)) {
                if (ending_) {
                    close(c);
                    return;
                }
                serve(c);
            }
        });
    }
    ~Server() {
        ending_ = true;
        sockaddr_in at{}; // one last visitor, so that accept() returns on every system
        at.sin_family = AF_INET, at.sin_addr.s_addr = htonl(INADDR_LOOPBACK), at.sin_port = htons(static_cast<std::uint16_t>(port));
        const int c = socket(AF_INET, SOCK_STREAM, 0);
        static_cast<void>(connect(c, reinterpret_cast<sockaddr *>(&at), sizeof at));
        thread_.join();
        close(c);
        close(fd_);
    }
    int port = 0;

private:
    int fd_;
    std::atomic<bool> ending_{false};
    std::thread thread_;
};

constexpr const char *kId = "PPSA20011";
const std::string kPicture = "\x89PNG\r\n\x1a\nthe disc's";

struct Console {
    fs::path root = fs::temp_directory_path() / ("mhf-tile-" + std::to_string(getpid()));
    fs::path title = root / "data/homebrew" / kId, app = root / "user/app" / kId, data = root / "data/mhforever", meta = root / "user/appmeta" / kId;
    std::atomic<bool> installed{true}, useful{true};
    std::atomic<int> busy{0}, taken{0}, scans{0}, helpers{0};
    std::string said, program = "a helper";

    Console() {
        fs::remove_all(root);
        write(title / "eboot.bin", "x"), write(title / "sce_sys/param.json", "{}"), write(title / "sce_sys/icon0.png", kPicture);
        write(title / "tile.elf", program), write(app / "icon0.png", "plain"), write(app / "mount.lnk", "x"), write(app / "sce_sys/icon0.png", "plain"), write(meta / "icon0.png", "plain");
        fs::create_directories(data);
    }
    ~Console() { fs::remove_all(root); }

    void shadow_mount(int c) {
        std::string in;
        char part[4096];
        while (in.find("\r\n\r\n") == std::string::npos) {
            const ssize_t n = recv(c, part, sizeof part, 0);
            if (n <= 0) return;
            in.append(part, static_cast<std::size_t>(n));
        }
        const std::size_t body_at = in.find("\r\n\r\n") + 4, length_at = in.find("Content-Length: ");
        const std::size_t length = length_at == std::string::npos ? 0 : std::strtoul(in.c_str() + length_at + 16, nullptr, 10);
        while (in.size() < body_at + length) {
            const ssize_t n = recv(c, part, sizeof part, 0);
            if (n <= 0) return;
            in.append(part, static_cast<std::size_t>(n));
        }
        std::string code = "200 OK", out = "{\"status\":0}";
        if (in.starts_with(std::string("GET /api/v1/games/icon?title_id=") + kId + " ")) {
            out = read(app / "icon0.png");
        } else if (in.starts_with("POST /api/v1/games ")) {
            // Another title first whose name has what must not confuse the reader; "/" as json-c writes it.
            out = std::string(R"({"status":0,"count":2,"games":[{"title_id":"PPSA00001","name":"a \"}] {","backport":{"title_id":"PPSA20011"},"installed":true},{"path":"\/data\/homebrew\/)") + kId +
                  R"(","source_type":"folder","title_id":")" + kId + R"(","installed":)" + (installed ? "true" : "false") + R"(,"managed":true,"source_available":true,"installed_pkg":false}]})";
        } else if (in.starts_with("POST /api/v1/games/uninstall ")) {
            EXPECT(in.substr(body_at) == std::string("{\"title_id\":\"") + kId + "\"}");
            if (busy > 0) --busy, code = "409 Conflict", out = R"({"status":16,"error":"busy","error_reason":"game_active"})";
            else ++taken, installed = false, fs::remove_all(app);
        } else if (in.starts_with("POST /api/v1/scan ")) {
            ++scans;
            write(app / "icon0.png", useful ? read(title / "sce_sys/icon0.png") : "plain"), write(app / "mount.lnk", "x");
            installed = true;
        } else {
            code = "404 Not Found";
        }
        out = "HTTP/1.1 " + code + "\r\nContent-Length: " + std::to_string(out.size()) + "\r\n\r\n" + out;
        EXPECT(send(c, out.data(), out.size(), 0) == static_cast<ssize_t>(out.size()));
    }
    void loader(int c) {
        std::string in;
        char part[4096];
        for (ssize_t n; (n = recv(c, part, sizeof part, 0)) > 0;) in.append(part, static_cast<std::size_t>(n));
        EXPECT(in == program);
        ++helpers;
    }
    // What the loader starts. The game (the process in the request) has ended.
    int helper(const char *path, int port) {
        const fs::path request = data / "tile.request";
        std::string id;
        int process = 0, asked = 0, registering = -1;
        std::ifstream(request) >> id >> process >> asked >> registering;
        EXPECT(id == kId && process == getpid() && asked == port);
        const pid_t gone = fork();
        if (gone == 0) _exit(0);
        waitpid(gone, nullptr, 0);
        write(request, id + " " + std::to_string(gone) + " " + std::to_string(port) + " " + std::to_string(registering) + "\n");
        const pid_t child = fork();
        if (child == 0) {
            setenv("MHF_TILE_ROOT", root.c_str(), 1), setenv("MHF_TILE_PORT", "1", 1);
            execl(path, path, static_cast<char *>(nullptr));
            _exit(127);
        }
        int status = 0;
        waitpid(child, &status, 0);
        EXPECT(!fs::exists(request));
        return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    }
};

void way_to_the_tile(const char *helper) {
    using mhf::ps5::bring_to_tile;
    Console console;
    Server shadow([&](int c) { console.shadow_mount(c); }), loader([&](int c) { console.loader(c); });
    mhf::ps5::TilePlaces places{kId, console.title, console.data, console.root / "sandbox", loader.port, 0};
    write(places.system / "data/shadowmount/config.ini", "debug=1\n api_port = " + std::to_string(shadow.port) + "\n");
    const auto log = [&](const std::string &line) { console.said += line + "\n"; };
    const auto wait_helper = [&](int n) {
        for (int i = 0; i < 2000 && console.helpers < n; ++i) usleep(1000);
        return console.helpers == n;
    };

    const auto plain = [&] {
        for (const fs::path &file : {console.app / "icon0.png", console.app / "sce_sys/icon0.png", console.meta / "icon0.png"}) write(file, "plain");
    };
    const auto everywhere = [&] {
        return read(console.app / "icon0.png") == kPicture && read(console.app / "sce_sys/icon0.png") == kPicture && read(console.meta / "icon0.png") == kPicture;
    };
    int started = 0;
    const auto start = [&] { return bring_to_tile(places, log) && wait_helper(++started); };

    // The copies are out of the title's reach: the helper writes them, and nothing is taken off the home screen.
    write(console.root / "user/app/PPSA00001/icon0.png", "another's");
    EXPECT(start() && console.said.find("copy in /user/app/PPSA20011 not written") != std::string::npos);
    EXPECT(console.helper(helper, shadow.port) == 0 && everywhere() && console.taken == 0 && console.scans == 0);
    EXPECT(read(console.root / "user/app/PPSA00001/icon0.png") == "another's" && !fs::exists(console.app / "icon0.png.tmp"));
    // The next start finds it right, and forgets the try.
    EXPECT(!bring_to_tile(places, log) && console.helpers == started && !fs::exists(console.data / "tile-tried.txt"));
    // A copy that is not there is not made; what is no picture is not copied.
    plain(), fs::remove(console.meta / "icon0.png");
    EXPECT(start() && console.helper(helper, shadow.port) == 3 && !fs::exists(console.meta / "icon0.png") && read(console.app / "icon0.png") == kPicture);
    plain(), write(console.title / "sce_sys/icon0.png", "no picture");
    EXPECT(start() && console.helper(helper, shadow.port) == 3 && read(console.app / "icon0.png") == "plain");
    write(console.title / "sce_sys/icon0.png", kPicture);
    // A helper that does not help is started twice, then no more.
    fs::remove(console.data / "tile-tried.txt");
    EXPECT(start() && start() && !bring_to_tile(places, log) && console.helpers == started);
    fs::remove(console.data / "tile-tried.txt");

    // Registering again, only when allowed: once for a picture, though the copies are right by then and the console is busy at first.
    places.may_register = true;
    console.busy = 2;
    write(console.root / "user/download" / kId / "download0.dat", "the system's");
    EXPECT(start() && console.helper(helper, shadow.port) == 0);
    EXPECT(console.taken == 1 && console.scans == 1 && console.installed && read(console.app / "icon0.png") == kPicture && read(console.title / "eboot.bin") == "x");
    EXPECT(!bring_to_tile(places, log) && console.helpers == started);
    // Not with anything else in the title's download folder, which taking it off would delete; the copies are written all the same.
    const auto again = [&] { fs::remove(console.data / "tile-registered.txt"), fs::remove(console.data / "tile-tried.txt"), plain(); };
    again(), write(console.root / "user/download" / kId / "save", "x");
    EXPECT(start() && console.helper(helper, shadow.port) == 2 && console.taken == 1 && everywhere() && fs::exists(console.root / "user/download" / kId / "save"));
    fs::remove(console.root / "user/download" / kId / "save");
    // Nor when the app's folder is not whole and it could not come back.
    again();
    EXPECT(start());
    fs::rename(console.title / "eboot.bin", console.title / "eboot.old");
    EXPECT(console.helper(helper, shadow.port) == 2 && console.taken == 1);
    places.may_register = false;

    // Without a loader nothing. Without ShadowMountPlus the helper looks itself, twice.
    again();
    const int loader_port = std::exchange(places.loader_port, 1);
    EXPECT(!bring_to_tile(places, log) && !fs::exists(console.data / "tile.request") && !fs::exists(console.data / "tile-tried.txt"));
    places.loader_port = loader_port, places.shadow_mount_port = 1;
    EXPECT(start() && start() && !bring_to_tile(places, log) && console.helpers == started);

    // The app's own icon, which is what the tile has unless the player wants the original one (no texture pack given).
    using mhf::ps5::refresh_tile;
    const std::string own = "\x89PNG\r\n\x1a\nour own";
    const auto all_own = [&] { return read(console.app / "icon0.png") == own && read(console.app / "sce_sys/icon0.png") == own && read(console.meta / "icon0.png") == own; };
    places.shadow_mount_port = 0;
    again();
    EXPECT(!refresh_tile(places, {}, {}, log) && read(console.title / "sce_sys/icon0.png") == kPicture && console.helpers == started); // a package without it
    write(console.title / "icon.png", own);
    for (const fs::path &file : {console.app / "icon0.png", console.app / "sce_sys/icon0.png", console.meta / "icon0.png"}) write(file, kPicture);
    // Another is there from before: ours comes back everywhere, and nobody is told of a new picture.
    EXPECT(!refresh_tile(places, {}, {}, log) && wait_helper(++started) && console.helper(helper, shadow.port) == 0);
    EXPECT(all_own() && read(console.title / "sce_sys/icon0.png") == own && read(console.title / "icon.png") == own);
    // Nothing to do: no helper, not at a first start either, nor when nobody says what the tile has.
    EXPECT(!refresh_tile(places, {}, {}, log) && console.helpers == started);
    places.shadow_mount_port = 1;
    EXPECT(!refresh_tile(places, {}, {}, log) && console.helpers == started);
    places.shadow_mount_port = 0;
    // An update brings a new icon of ours into the folder; the tile follows.
    const std::string newer = own + ", newer";
    write(console.title / "icon.png", newer), write(console.title / "sce_sys/icon0.png", newer);
    EXPECT(!refresh_tile(places, {}, {}, log) && wait_helper(++started) && console.helper(helper, shadow.port) == 0 && read(console.app / "icon0.png") == newer);
    // The player's wish with a pack that is gone or has no such pictures: ours stays.
    const std::string disc = "ULUS10391";
    const fs::path pack = console.root / "pack";
    EXPECT(!refresh_tile(places, pack, disc, log) && console.helpers == started && read(console.title / "sce_sys/icon0.png") == newer);
    paint_pack(pack, 960, 0.0);
    EXPECT(!refresh_tile(places, pack, disc, log) && console.helpers == started && read(console.title / "sce_sys/icon0.png") == newer);
    // With a good one: on, nothing to do in the next start, and off again; on once more it is not made anew.
    paint_pack(pack, 960);
    console.said.clear();
    EXPECT(refresh_tile(places, pack, disc, log) && wait_helper(++started) && console.helper(helper, shadow.port) == 0);
    const std::string original = read(console.app / "icon0.png");
    EXPECT(original.size() > 1000 && original != newer && original == read(console.data / "original-icon.png") && console.said.find("made in ") != std::string::npos);
    EXPECT(console.said.find(console.root.string()) == std::string::npos && console.said.find(".png") == std::string::npos); // the player's files stay out of the log
    EXPECT(!refresh_tile(places, pack, disc, log) && console.helpers == started);
    EXPECT(!refresh_tile(places, {}, disc, log) && wait_helper(++started) && console.helper(helper, shadow.port) == 0 && read(console.meta / "icon0.png") == newer);
    console.said.clear();
    EXPECT(refresh_tile(places, pack, disc, log) && wait_helper(++started) && console.helper(helper, shadow.port) == 0 && read(console.meta / "icon0.png") == original);
    EXPECT(console.said.find("made before") != std::string::npos);
    fs::remove_all(pack); // the pack is gone: ours comes back
    EXPECT(!refresh_tile(places, pack, disc, log) && wait_helper(++started) && console.helper(helper, shadow.port) == 0 && read(console.meta / "icon0.png") == newer);
    write(console.title / "sce_sys/icon0.png", kPicture);

    // Where the title can write the copies itself, that is all.
    again(), places.system = console.root;
    EXPECT(bring_to_tile(places, log) && everywhere());
    EXPECT(!fs::exists(console.app / "icon0.png.tmp") && !bring_to_tile(places, log) && console.helpers == started);
}

const std::uint8_t *at(const Image &p, int x, int y) { return &p.levels[0][(static_cast<std::size_t>(y) * p.width + static_cast<std::size_t>(x)) * 4]; }
bool like(const std::uint8_t *p, int r, int g, int b) { return std::abs(p[0] - r) < 8 && std::abs(p[1] - g) < 8 && std::abs(p[2] - b) < 8; }

void the_picture() {
    using mhf::ps5::compose_original_icon;
    std::string note;
    std::optional<Image> first;
    for (const int wide : {2048, 960, 3840}) {
        const auto icon = compose_original_icon(behind(wide), sign(wide), note);
        EXPECT(icon && icon->width == 512 && icon->height == 512 && icon->levels[0].size() == 512u * 512u * 4u && note.find("logo 0.36") == 0);
        if (!icon) continue;
        EXPECT(like(at(*icon, 1, 5), 0, 0, 255) && like(at(*icon, 100, 5), 0x20, 0xa0, 0x20)); // the square starts right of the red strip; not made lighter
        EXPECT(like(at(*icon, 500, 505), 0x20, 0xa0, 0x20)); // the sky and the bird are not there
        EXPECT(like(at(*icon, 256, 268), 0xe0, 0xa0, 0x10));  // the gold field, whole
        EXPECT(like(at(*icon, 256, 340), 0x80, 0x90, 0xa0));  // what the black encloses belongs to it
        EXPECT(at(*icon, 256, 376)[1] < 0x70);                 // the shadow below it
        bool opaque = true;
        for (std::size_t i = 3; i < icon->levels[0].size(); i += 4) opaque = opaque && icon->levels[0][i] == 255;
        EXPECT(opaque);
        if (!first) first = icon;
        else for (const auto &[x, y] : {std::pair{30, 30}, std::pair{256, 200}, std::pair{400, 268}, std::pair{250, 480}}) {
            const std::uint8_t *p = at(*first, x, y);
            EXPECT(like(at(*icon, x, y), p[0], p[1], p[2])); // the same in every size
        }
    }
    // Too little or too much left over, and pictures of another shape: none.
    EXPECT(!compose_original_icon(behind(960), sign(960, 0.0), note) && !compose_original_icon(behind(960), sign(960, 0.3), note));
    EXPECT(!compose_original_icon(behind(960), sign(960, 0.9), note) && note.find("cannot be cut out") != std::string::npos);
    EXPECT(!compose_original_icon(behind(960), paint(960, 960, [](double, double) { return 0u; }), note) && note.find("shape") != std::string::npos);
    EXPECT(!compose_original_icon({}, sign(960), note));
}

void from_packs() {
    using namespace mhf::ps5;
    const fs::path root = fs::temp_directory_path() / ("mhf-tile-pack-" + std::to_string(getpid())), keep = root / "data", folder = root / "Folder", zip = root / "all.zip";
    fs::remove_all(root), fs::create_directories(keep);
    const std::string disc = "ULUS10391";
    std::string note;
    const auto has = [&](const char *part) { return note.find(part) != std::string::npos; };
    EXPECT(!pack_has_icon({}, disc) && !pack_has_icon(folder, disc) && original_icon(folder, disc, keep, note).empty());
    paint_pack(folder, 960);
    EXPECT(pack_has_icon(folder, disc) && !fs::exists(keep / "original-icon.png"));
    const std::string icon = original_icon(folder, disc, keep, note);
    EXPECT(icon.starts_with("\x89PNG") && has("made in ") && has(" MB") && read(keep / "original-icon.png") == icon);
    EXPECT(original_icon(folder, disc, keep, note) == icon && note == "made before");
    // Another picture in the pack, or the kept one damaged: made again.
    write_picture(folder / "first.png", sign(960, 0.65));
    const std::string other = original_icon(folder, disc, keep, note);
    EXPECT(!other.empty() && other != icon && has("made in "));
    write(keep / "original-icon.png", "x");
    EXPECT(original_icon(folder, disc, keep, note) == other && has("made in "));
    // The same from a ZIP file, in a folder of it.
    write_picture(folder / "first.png", sign(960));
    const auto bytes = mhf::test::zip({{"Some pack/textures.ini", kIni}, {"Some pack/Menu/wall.png", read(folder / "Menu/wall.png")}, {"Some pack/first.png", read(folder / "first.png")}});
    write(zip, {bytes.begin(), bytes.end()});
    EXPECT(pack_has_icon(zip, disc) && original_icon(zip, disc, keep, note) == icon && has("made in "));
    EXPECT(original_icon(zip, disc, keep, note) == icon && note == "made before");
    // One that gives none is looked at once.
    write_picture(folder / "first.png", sign(960, 0.0));
    EXPECT(original_icon(folder, disc, keep, note).empty() && has("cannot be cut out"));
    EXPECT(original_icon(folder, disc, keep, note).empty() && has("found out before"));
    // A pack without one of them, or whose file is missing.
    fs::remove(folder / "first.png");
    EXPECT(!pack_has_icon(folder, disc) && original_icon(folder, disc, keep, note).empty());
    write(folder / "textures.ini", kIni.substr(0, kIni.find("091df")));
    EXPECT(!pack_has_icon(folder, disc) && original_icon(folder, disc, keep, note).empty() && !has("mhf-tile-pack"));

    if (const char *real = std::getenv("MHF_TILE_ICON_PACK")) {
        EXPECT(pack_has_icon(real, disc));
        const std::string made = original_icon(real, disc, keep, note);
        EXPECT(!made.empty());
        std::printf("the pack's icon: %s\n", note.c_str());
        if (const char *out = std::getenv("MHF_TILE_ICON_OUT")) write(out, made);
    }
    fs::remove_all(root);
}
} // namespace

int main(int argc, char **argv) {
    the_picture();
    from_packs();
    if (argc > 1) way_to_the_tile(argv[1]);
    std::printf("tile_icon: %s\n", failures == 0 ? "ok" : "FAILED");
    return failures == 0 ? 0 : 1;
}
