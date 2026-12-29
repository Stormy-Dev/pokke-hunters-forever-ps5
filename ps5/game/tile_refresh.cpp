// SPDX-License-Identifier: GPL-3.0-or-later
#include "tile_refresh.hpp"

#include "tile_icon.hpp"
#include "tile/local_http.h"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <system_error>

namespace mhf::ps5 {
namespace {

namespace fs = std::filesystem;
constexpr int kTries = 2;

std::string contents(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Whole or not at all. The error's number, 0 when it is written.
int write_whole(const fs::path &file, const std::string &bytes) {
    const std::string temp = file.string() + ".tmp";
    errno = 0;
    std::FILE *out = std::fopen(temp.c_str(), "wb");
    if (out == nullptr) return errno != 0 ? errno : EIO;
    const bool written = std::fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size();
    const bool closed = std::fclose(out) == 0;
    if (written && closed && std::rename(temp.c_str(), file.c_str()) == 0) return 0;
    const int error = errno != 0 ? errno : EIO;
    std::remove(temp.c_str());
    return error;
}

std::string mark(const std::string &bytes) { // FNV-1a
    std::uint64_t h = 14695981039346656037ull;
    for (const char c : bytes) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    return std::to_string(h);
}

int port_of(const TilePlaces &places) {
    if (places.shadow_mount_port != 0) return places.shadow_mount_port;
    std::ifstream config(places.system / "data/shadowmount/config.ini");
    for (std::string line; std::getline(config, line);) {
        const std::size_t name = line.find_first_not_of(" \t"), equals = line.find('=');
        if (name == std::string::npos || equals == std::string::npos || line.compare(name, 8, "api_port") != 0) continue;
        const int port = std::atoi(line.c_str() + equals + 1);
        if (port > 0 && port < 65536) return port;
    }
    return kShadowMountPort;
}

// The title's own copies. True when all that are there have the picture now; `news`: one of them was another.
bool write_copies(const TilePlaces &places, const std::string &picture, bool &news, const std::function<void(const std::string &)> &log) {
    bool all = true;
    for (const fs::path &file : {places.system / "user/appmeta" / places.title_id / "icon0.png", places.system / "user/app" / places.title_id / "icon0.png",
                                 places.system / "user/app" / places.title_id / "sce_sys/icon0.png"}) {
        const std::string folder = file.lexically_relative(places.system).parent_path().generic_string();
        std::error_code ec;
        if (contents(file) == picture) continue;
        // Only over a copy that is there: a new file would mean nothing to the system.
        const int error = fs::is_regular_file(file, ec) ? write_whole(file, picture) : (ec ? ec.value() : ENOENT);
        log("tile: copy in /" + folder + (error == 0 ? " written" : " not written: " + std::generic_category().message(error)));
        if (error == 0) news = true;
        else if (error != ENOENT || !folder.ends_with("sce_sys")) all = false; // the third is not always there
    }
    return all;
}

bool start_helper(const TilePlaces &places, int port, const std::function<void(const std::string &)> &log) {
    const std::string program = contents(places.title_dir / "tile.elf");
    if (program.empty()) {
        log("tile: this package has no tile.elf");
        return false;
    }
    const int loader = local_connect(places.loader_port, 5);
    if (loader < 0) {
        log("tile: no payload loader answers, the tile stays as it is");
        return false;
    }
    const fs::path request = places.data / "tile.request";
    bool sent = write_whole(request, places.title_id + " " + std::to_string(getpid()) + " " + std::to_string(port) + (places.may_register ? " 1\n" : " 0\n")) == 0;
    sent = sent && local_send(loader, program.data(), program.size());
    close(loader);
    if (!sent) {
        std::error_code ec;
        fs::remove(request, ec);
        log("tile: the helper could not be started");
    }
    return sent;
}

} // namespace

bool bring_to_tile(const TilePlaces &places, const std::function<void(const std::string &)> &log, bool sure) {
    const std::string picture = contents(places.title_dir / "sce_sys/icon0.png");
    if (picture.empty()) return false;
    bool news = false;
    if (write_copies(places, picture, news, log) && !places.may_register) return news;

    const int port = port_of(places);
    char *answer = nullptr;
    std::size_t size = 0;
    const int status = local_http(port, ("/api/v1/games/icon?title_id=" + places.title_id).c_str(), nullptr, 3, &answer, &size);
    const std::string shown = status == 200 ? std::string(answer, size) : std::string();
    std::free(answer);
    const fs::path tried_file = places.data / "tile-tried.txt", registered_file = places.data / "tile-registered.txt";
    std::error_code ec;
    // Without ShadowMountPlus nobody says what the tile has: the helper looks itself, and is started kTries times.
    if (status != 200) log("tile: ShadowMountPlus does not say what the tile has (" + std::to_string(status) + ")");
    if (status != 200 && !sure) return news;
    const bool registering = places.may_register && contents(registered_file) != mark(picture);
    if (shown == picture && !registering) {
        fs::remove(tried_file, ec);
        log("tile: it has the right picture");
        return news;
    }
    const std::string now = mark(shown) + " " + mark(picture);
    int tries = 0;
    {
        std::ifstream in(tried_file);
        std::string a, b;
        int n = 0;
        if (in >> a >> b >> n && a + " " + b == now) tries = n;
    }
    if (tries >= kTries) {
        log("tile: the helper did not change its picture, not tried any more");
        return false;
    }
    // Counted first: without the count every start of the game would try it again.
    if (write_whole(tried_file, now + " " + std::to_string(tries + 1) + "\n") != 0) return false;
    if (!start_helper(places, port, log)) {
        fs::remove(tried_file, ec);
        return false;
    }
    if (registering) static_cast<void>(write_whole(registered_file, mark(picture)));
    log(registering ? "tile: the helper writes the picture, and registers the app again when the game is closed" : "tile: the helper writes the picture");
    return true;
}

bool refresh_tile(const TilePlaces &places, const fs::path &pack, const std::string &disc, const std::function<void(const std::string &)> &log) {
    const fs::path file = places.title_dir / "sce_sys/icon0.png";
    // Puts `picture` where the title has its icon. `other`: there was another.
    const auto put = [&](const std::string &picture, const char *whose, bool &other) {
        other = contents(file) != picture;
        if (other && write_whole(file, picture) != 0) {
            log(std::string("tile: ") + whose + " icon could not be written");
            return false;
        }
        log(std::string("tile icon ") + (other ? "written: " : "unchanged: ") + whose);
        return true;
    };
    bool other = false;
    if (!pack.empty()) {
        std::string note;
        const std::string original = original_icon(pack, disc, places.data, note);
        log((original.empty() ? "tile: no original icon: " : "tile: the original icon: ") + note);
        if (!original.empty()) return put(original, "the game's original", other) && bring_to_tile(places, log);
    }
    const std::string own = contents(places.title_dir / "icon.png");
    if (own.empty()) {
        log("tile: this package has no icon.png, the tile stays as it is");
        return false;
    }
    if (put(own, "the app's own", other)) static_cast<void>(bring_to_tile(places, log, other));
    return false;
}

} // namespace mhf::ps5
