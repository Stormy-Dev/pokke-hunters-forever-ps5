// SPDX-License-Identifier: GPL-3.0-or-later
// The network gives a soft edge back sharp, the same for each picture of several, and the pack made of a disc is whole, also after being broken off.
// The disc's part needs MHF_TEST_ISO and MHF_TEST_EXE; the network there is a plain enlargement, for its speed. Nothing of the game is kept.
#include "disc_textures.hpp"
#include "once_only.hpp"
#include "sharp_pack.hpp"
#include "texture_images.hpp"
#include "texture_pack.hpp"
#include "upscale_net.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

#include <unistd.h>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char *);
using namespace mhf::ps5;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(x) ((x) ? void() : void((std::printf("%d: %s\n", __LINE__, #x), ++failures)))

static void network(const char *model) {
    std::string error;
    CHECK(UpscaleNet::open(vkGetInstanceProcAddr, "/none", error) == nullptr && !error.empty());
    const auto net = UpscaleNet::open(vkGetInstanceProcAddr, model, error);
    if (net == nullptr) return std::printf("no network: %s\n", error.c_str()), CHECK(net != nullptr);
    // Left dark, right light, the way from one to the other four texels wide; the second picture the other way round.
    constexpr std::uint32_t kSide = 16;
    std::vector<std::uint8_t> in, out;
    for (const bool turned : {false, true}) {
        for (std::uint32_t i = 0; i < kSide * kSide; ++i) {
            const int x = static_cast<int>(turned ? kSide - 1 - i % kSide : i % kSide);
            const int v = std::clamp(40 + (x - 6) * 40, 40, 200);
            in.insert(in.end(), {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v / 2), 30});
        }
    }
    CHECK(net->run(in, kSide, kSide, 2, out, error) && out.size() == in.size() * 16);
    if (out.size() != in.size() * 16) return;
    const auto at = [&](std::uint32_t picture, std::uint32_t x, std::uint32_t y, std::uint32_t c) { return int{out[((picture * 64 + y) * 64 + x) * 3 + c]}; };
    for (const std::uint32_t y : {20u, 32u, 44u}) {
        CHECK(std::abs(at(0, 8, y, 0) - 40) < 12 && std::abs(at(0, 56, y, 0) - 200) < 12 && std::abs(at(0, 56, y, 1) - 100) < 12 && std::abs(at(0, 56, y, 2) - 30) < 12);
        CHECK(std::abs(at(1, 8, y, 0) - 200) < 12 && std::abs(at(1, 56, y, 0) - 40) < 12);
    }
    CHECK(!net->run(in, 4096, 4096, 1, out, error));
}

static void disc(const char *iso, const char *exe) {
    const fs::path folder = fs::temp_directory_path() / ("mhf-sharp-test-" + std::to_string(getpid())); // two of these tests run at once
    fs::remove_all(folder);
    fs::create_directories(folder);
    SharpPackJob job;
    job.image = iso;
    job.executable = exe;
    job.max_texels = 2 * 290 * 290;
    job.limit = 500; // the menus' pictures first
    int runs = 0;
    std::atomic<bool> stop{false};
    job.upscale = [&](std::span<const std::uint8_t> rgb, std::uint32_t w, std::uint32_t h, std::uint32_t pictures, std::vector<std::uint8_t> &out) {
        ++runs;
        CHECK((w + 2) * (h + 2) * pictures <= job.max_texels);
        out.resize(rgb.size() * 16);
        for (std::size_t i = 0; i < out.size() / 3; ++i) {
            const std::size_t x = i % (w * 4) / 4, y = i / (w * 4) / 4;
            for (std::size_t c = 0; c < 3; ++c) out[i * 3 + c] = rgb[(y * w + x) * 3 + c];
        }
        return true;
    };
    mhf::psp::setup::Control control;
    control.stop = &stop;
    job.file = folder / "whole.zip";
    CHECK(!make_sharp_pack(job, control));
    const int all = runs;
    runs = 0;
    job.file = folder / "broken.zip";
    control.report = [&](const auto &p) { stop = p.done * 3 > p.total; };
    CHECK(make_sharp_pack(job, control).code == mhf::psp::setup::SetupErrorCode::stopped && !fs::exists(job.file) && runs < all);
    const fs::path part = fs::path(job.file) += ".part";
    CHECK(fs::exists(part) && fs::file_size(part) > 10000);
    fs::resize_file(part, fs::file_size(part) - 777); // the power went off
    control.report = {};
    stop = false;
    const int first = runs;
    CHECK(!make_sharp_pack(job, control) && runs - first < all && !fs::exists(part));
    fs::rename(job.file, part); // a whole pack of an older version: nothing is made twice, and it is whole again
    const int second = runs;
    CHECK(!make_sharp_pack(job, control) && runs == second && !fs::exists(part));

    { // Through two networks: the world's textures eight times as large, the menus' four times, each with its own colours.
        SharpPackJob twice = job;
        twice.file = folder / "twice.zip";
        twice.limit = 1500;
        twice.upscale_first = job.upscale;
        CHECK(!make_sharp_pack(twice, control));
        std::vector<DiscTexture> all_textures;
        std::string why;
        CHECK(read_disc_textures(iso, exe, all_textures, [](auto, auto) { return true; }));
        const auto pack = mhf::psp::textures::Pack::open(twice.file, "ULUS10391", why);
        CHECK(pack != nullptr);
        const auto kept = std::count_if(all_textures.begin(), all_textures.end(), [](const DiscTexture &t) { return worth_sharpening(t) && once_only(t.names[0]); });
        std::printf("%d go through the second network alone\n", static_cast<int>(kept));
        CHECK(kept == static_cast<std::ptrdiff_t>(kOnceOnly.size())); // each is on this disc, and once
        CHECK(!once_only("00000000ffffffffffffffff") && !once_only("short"));
        int four = 0, eight = 0, wrong = 0;
        for (const DiscTexture &t : all_textures) {
            if (pack == nullptr) break;
            mhf::psp::textures::Key key{std::stoull(t.names[0].substr(0, 16), nullptr, 16), static_cast<std::uint32_t>(std::stoul(t.names[0].substr(16), nullptr, 16))};
            key.cache |= 0x09123450ull << 32;
            const auto match = pack->find(key);
            if (match.entry == nullptr) continue;
            const bool once = once_only(t.names[0]);
            const std::uint32_t size = once ? 4 : 8;
            mhf::psp::textures::Image image;
            if (!mhf::psp::textures::decode_image(pack->path_of(match.entry->image()), image, why) || image.width != t.field_width * size || image.height != t.field_height * size) {
                ++wrong;
                continue;
            }
            ++(once ? four : eight);
            const auto pixels = t.pixels();
            double off = 0;
            std::size_t seen = 0;
            for (std::size_t i = 0; i < pixels.size(); ++i) {
                if (pixels[i] >> 24 <= 8) continue;
                ++seen;
                for (std::uint32_t c = 0; c < 3; ++c) { // the mean over the texel
                    int sum = 0;
                    for (std::uint32_t k = 0; k < size * size; ++k) sum += image.levels[0][((i / t.width * size + k / size) * image.width + i % t.width * size + k % size) * 4 + c];
                    off += std::abs(static_cast<double>(sum) / (size * size) - static_cast<double>(pixels[i] >> (8 * c) & 255));
                }
            }
            if (seen != 0 && off / static_cast<double>(seen * 3) > 8) ++wrong;
        }
        std::printf("twice: %d at four times, %d at eight times, %d wrong\n", four, eight, wrong);
        CHECK(eight > 500 && wrong == 0);
    }

    std::vector<DiscTexture> textures;
    CHECK(read_disc_textures(iso, exe, textures, [](auto, auto) { return true; }) && textures.size() > 6000);
    std::string error;
    for (const char *name : {"whole.zip", "broken.zip"}) {
        const auto pack = mhf::psp::textures::Pack::open(folder / name, "ULUS10391", error);
        CHECK(pack != nullptr);
        if (pack == nullptr) return;
        int found = 0, same = 0, smaller = 0;
        double worst = 0;
        for (const DiscTexture &t : textures) {
            mhf::psp::textures::Key key{std::stoull(t.names[0].substr(0, 16), nullptr, 16), static_cast<std::uint32_t>(std::stoul(t.names[0].substr(16), nullptr, 16))};
            key.cache |= 0x09123450ull << 32; // wherever the game puts it
            const auto match = pack->find(key);
            if (match.entry == nullptr) continue;
            CHECK(worth_sharpening(t));
            ++found;
            smaller += t.width != t.field_width ? 1 : 0;
            mhf::psp::textures::Image image;
            if (!mhf::psp::textures::decode_image(pack->path_of(match.entry->image()), image, error) || image.width != t.field_width * 4 || image.height != t.field_height * 4) continue;
            const auto pixels = t.pixels();
            std::size_t good = 0;
            double off = 0;
            for (std::size_t i = 0; i < pixels.size(); ++i) {
                const std::size_t at = (i / t.width * 4 + 2) * image.width + (i % t.width) * 4 + 2;
                const std::uint8_t *p = &image.levels[0][at * 4];
                good += (pixels[i] >> 24) <= 8 ? p[3] <= 8 : p[3] == pixels[i] >> 24;
                for (int c = 0; c < 3 && pixels[i] >> 24 > 8; ++c) off += std::abs(int{p[c]} - static_cast<int>(pixels[i] >> (8 * c) & 255));
            }
            off /= static_cast<double>(pixels.size() * 3);
            worst = std::max(worst, off);
            same += good == pixels.size() && off < 6 ? 1 : 0; // the colours went through a JPEG
        }
        std::printf("%s: %d textures, %d of them the disc's (alpha exact, colours off by %.1f of 255 at most on average), %.1f KB each\n", name, found, same, worst,
                    static_cast<double>(fs::file_size(folder / name)) / 1000 / std::max(1, found));
        CHECK(found >= 500 && same == found && smaller > 0);
    }
    fs::remove_all(folder);
}

int main(int argc, char **argv) {
    if (argc > 1 && fs::exists(argv[1])) network(argv[1]);
    else std::puts("no model: the network is not tested");
    if (const char *iso = std::getenv("MHF_TEST_ISO"), *exe = std::getenv("MHF_TEST_EXE"); iso != nullptr && exe != nullptr) disc(iso, exe);
    std::printf("%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
