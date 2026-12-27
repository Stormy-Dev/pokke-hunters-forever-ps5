// KTX2 images of texture packs (frontend/texture_images.*): a file with mips, plain and packed with Zstandard, gives its
// colours; cut short or damaged it is refused or gives a picture of the size it says, and never reads past its end (run
// under MHF_SANITIZE). The files are made here: blocks of one colour need no encoder.

#include "texture_images.hpp"

#include "check.hpp"
#include "zstd.h"

#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace mhf::psp::textures;
namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;

constexpr std::uint32_t kSide = 32, kLevels = 3;
constexpr std::size_t kHeader = 80, kDfd = kHeader + 24 * kLevels, kDfdSize = 44;

void put(Bytes &out, std::size_t at, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) out[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
}

std::uint32_t colour_of(std::uint32_t level) { return 0xFF102030u + level * 0x00203040u; } // ABGR

// A UASTC texture of kSide with kLevels levels, each of one colour.
Bytes make_ktx2(bool zstd) {
    static constexpr std::uint8_t kMagic[12] = {0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n'};
    Bytes out(kDfd + kDfdSize);
    std::memcpy(out.data(), kMagic, sizeof kMagic);
    put(out, 16, 1, 4); // type size
    put(out, 20, kSide, 4);
    put(out, 24, kSide, 4);
    put(out, 36, 1, 4); // faces
    put(out, 40, kLevels, 4);
    put(out, 44, zstd ? 2 : 0, 4);
    put(out, 48, kDfd, 4);
    put(out, 52, kDfdSize, 4);
    put(out, kDfd, kDfdSize, 4);
    put(out, kDfd + 8, 2u | 40u << 16, 4);
    put(out, kDfd + 12, 166u | 1u << 8 | 2u << 16, 4); // UASTC, BT.709, sRGB
    put(out, kDfd + 16, 3u | 3u << 8, 4);              // blocks of 4x4
    put(out, kDfd + 20, 16, 4);
    put(out, kDfd + 28, 127u << 16 | 3u << 24, 4); // RGBA
    put(out, kDfd + 40, 0xFFFFFFFFu, 4);
    for (std::uint32_t level = 0; level < kLevels; ++level) {
        const std::size_t blocks = ((kSide >> level) + 3) / 4;
        Bytes data(blocks * blocks * 16);
        // UASTC mode 8, one colour: the mode's 5 bits, then red, green, blue and alpha.
        for (std::size_t at = 0; at < data.size(); at += 16) put(data, at, 0x17u | std::uint64_t{colour_of(level)} << 5, 8);
        const std::size_t plain = data.size();
        if (zstd) {
            Bytes packed(ZSTD_compressBound(plain));
            packed.resize(ZSTD_compress(packed.data(), packed.size(), data.data(), plain, 3));
            data = packed;
        }
        out.resize((out.size() + 15) / 16 * 16);
        put(out, kHeader + 24 * level, out.size(), 8);
        put(out, kHeader + 24 * level + 8, data.size(), 8);
        put(out, kHeader + 24 * level + 16, plain, 8);
        out.insert(out.end(), data.begin(), data.end());
    }
    return out;
}

bool decode(const fs::path &path, const Bytes &file, std::size_t size, Image &image) {
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(file.data()), static_cast<std::streamsize>(size));
    std::string error;
    const bool ok = decode_image(path, image, error);
    MHF_CHECK(ok || !error.empty());
    return ok;
}

} // namespace

int main() {
    const fs::path path = fs::temp_directory_path() / "mhf_test_texture_images.ktx2";
    for (const bool zstd : {false, true}) {
        const Bytes file = make_ktx2(zstd);
        Image image;
        MHF_CHECK(decode(path, file, file.size(), image));
        MHF_CHECK(image.width == kSide && image.height == kSide && image.levels.size() == kLevels);
        for (std::uint32_t level = 0; level < image.levels.size(); ++level) {
            const Bytes &pixels = image.levels[level];
            MHF_CHECK(pixels.size() == std::size_t{kSide >> level} * (kSide >> level) * 4);
            bool same = true;
            for (std::size_t i = 0; i < pixels.size(); ++i) same = same && pixels[i] == static_cast<std::uint8_t>(colour_of(level) >> (8 * (i % 4)));
            MHF_CHECK(same);
        }
        // A copy that stopped.
        for (std::size_t size = 1; size < file.size(); size += 7) MHF_CHECK(!decode(path, file, size, image));
        // Bytes changed, most of them in the tables at the start (not the size: a big empty picture only takes time).
        std::uint32_t random = 1;
        const auto next = [&random](std::size_t below) { return (random = random * 1664525u + 1013904223u) / 65536u % below; };
        for (int round = 0; round < 600; ++round) {
            Bytes damaged = file;
            for (std::size_t k = next(5) + 1; k > 0; --k) damaged[28 + next((next(4) == 0 ? file.size() : kDfd + kDfdSize) - 28)] = static_cast<std::uint8_t>(next(256));
            if (decode(path, damaged, damaged.size(), image)) {
                MHF_CHECK(!image.levels.empty() && image.levels[0].size() == std::size_t{image.width} * image.height * 4);
            }
        }
    }
    fs::remove(path);
    return mhf::test::finish("test_texture_images");
}
