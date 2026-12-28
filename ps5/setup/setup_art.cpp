// SPDX-License-Identifier: GPL-3.0-or-later
#include "setup_art.hpp"

#include "data_bin.hpp"
#include "iso9660.hpp"

#include <algorithm>
#include <exception>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace mhf::ps5 {
namespace {

// The same in the American and the European release (DATA.BIN has 6657 files in both; checked 2026-12-27).
constexpr std::uint32_t kMapFile = 30, kPorterFile = 37;
constexpr std::uint32_t kMaxFile = 1u << 20;

std::uint32_t word(std::span<const std::uint8_t> b, std::size_t at) {
    return static_cast<std::uint32_t>(b[at]) | static_cast<std::uint32_t>(b[at + 1]) << 8 | static_cast<std::uint32_t>(b[at + 2]) << 16 |
           static_cast<std::uint32_t>(b[at + 3]) << 24;
}

std::uint32_t premultiplied(std::uint32_t c) {
    const std::uint32_t a = c >> 24;
    std::uint32_t out = a << 24;
    for (unsigned shift = 0; shift < 24; shift += 8) out |= (((c >> shift) & 255u) * a + 127u) / 255u << shift;
    return out;
}

SetupPicture cut(const SetupPicture &from, int x, int y, int w, int h, int width, int left) {
    SetupPicture out{width, h, std::vector<std::uint32_t>(static_cast<std::size_t>(width) * static_cast<std::size_t>(h))};
    for (int row = 0; row < h; ++row) {
        for (int column = 0; column < w; ++column) {
            const int to = left + column;
            if (to < 0 || to >= width) continue;
            out.pixels[static_cast<std::size_t>(row * width + to)] = from.pixels[static_cast<std::size_t>((y + row) * from.width + x + column)];
        }
    }
    return out;
}

} // namespace

std::optional<SetupPicture> decode_tmh(std::span<const std::uint8_t> tmh, unsigned index) {
    constexpr std::string_view kMagic = ".TMH0.14";
    if (tmh.size() < 16 || !std::equal(kMagic.begin(), kMagic.end(), tmh.begin()) || index >= word(tmh, 8)) return std::nullopt;
    std::size_t at = 16;
    for (unsigned i = 0;; ++i) {
        if (at > tmh.size() || tmh.size() - at < 32) return std::nullopt;
        const std::size_t size = word(tmh, at);
        if (size < 32 || size > tmh.size() - at) return std::nullopt;
        if (i < index) {
            at += size;
            continue;
        }
        const std::size_t width = word(tmh, at + 28) & 0xFFFFu, height = word(tmh, at + 28) >> 16;
        if (word(tmh, at + 24) != 5 || width == 0 || width > 512 || width % 16 != 0 || height == 0 || height > 512) return std::nullopt;
        const std::size_t bytes = width * ((height + 7) / 8 * 8), palette = 32 + bytes;
        if (palette + 16 + 1024 > size) return std::nullopt;
        if (word(tmh, at + palette + 8) != 3 || word(tmh, at + palette + 12) != 256) return std::nullopt; // 256 colours, RGBA8888
        SetupPicture out{static_cast<int>(width), static_cast<int>(height), std::vector<std::uint32_t>(width * height)};
        for (std::size_t y = 0; y < height; ++y) {
            for (std::size_t x = 0; x < width; ++x) { // blocks of 16 bytes by 8 rows
                const std::uint8_t c = tmh[at + 32 + y / 8 * width * 8 + x / 16 * 128 + y % 8 * 16 + x % 16];
                out.pixels[y * width + x] = premultiplied(word(tmh, at + palette + 16 + std::size_t{c} * 4));
            }
        }
        return out;
    }
}

std::optional<SetupArt> load_setup_art(const std::filesystem::path &iso_path, const std::filesystem::path &executable, std::string &note) {
    try {
        std::ifstream file(executable, std::ios::binary);
        const std::vector<std::uint8_t> exe((std::istreambuf_iterator<char>(file)), {});
        if (exe.empty()) {
            note = "no executable to read DATA.BIN with";
            return std::nullopt;
        }
        psp::IsoImage iso(iso_path);
        const auto entry = iso.find("/PSP_GAME/USRDIR/DATA.BIN");
        if (!entry) {
            note = "the disc image has no DATA.BIN";
            return std::nullopt;
        }
        const auto data = mhfu::DataBin::open([&](std::uint64_t offset, std::size_t size) { return iso.read_file(*entry, offset, size); },
                                              entry->size, mhfu::find_substitution_table_candidates(exe));
        if (!data || data->files().size() <= kPorterFile || data->files()[kMapFile].size > kMaxFile || data->files()[kPorterFile].size > kMaxFile) {
            note = "DATA.BIN is not as expected";
            return std::nullopt;
        }
        const auto map = decode_tmh(data->read(kMapFile), 0), porters = decode_tmh(data->read(kPorterFile), 0);
        if (!map || map->width != 480 || map->height != 296 || !porters || porters->width != 256 || porters->height != 256) {
            note = "the pictures are not as expected";
            return std::nullopt;
        }
        SetupArt art;
        art.map = cut(*map, 0, 0, 480, 272, 480, 0); // below it are the letters of "Now loading"
        // The second row of the sheet: x, width, and where the frame goes so that the body stays in place.
        constexpr int kFrames[4][3] = {{0, 60, 0}, {60, 60, 6}, {120, 54, 3}, {181, 45, 9}};
        for (std::size_t i = 0; i < 4; ++i) art.porters[i] = cut(*porters, kFrames[i][0], 62, kFrames[i][1], 62, 64, kFrames[i][2]);
        note = "map and porters";
        return art;
    } catch (const std::exception &e) {
        note = e.what();
        return std::nullopt;
    }
}

} // namespace mhf::ps5
