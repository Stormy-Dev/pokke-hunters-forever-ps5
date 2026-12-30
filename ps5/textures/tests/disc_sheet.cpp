// SPDX-License-Identifier: GPL-3.0-or-later
// disc_sheet <iso> <executable.elf> <out folder> [<folder of dumped textures>...]: every texture of the disc on sheets, to look at (never committed), and how
// many of the ones seen in the game are among them.
#include "disc_textures.hpp"
#include "texture_images.hpp"

#include <cstdio>
#include <map>
#include <set>

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    std::vector<mhf::ps5::DiscTexture> all;
    if (!mhf::ps5::read_disc_textures(argv[1], argv[2], all, [](auto, auto) { return true; })) return std::puts("cannot be read"), 1;
    std::map<std::string, std::vector<const mhf::ps5::DiscTexture *>> groups;
    std::set<std::string> names;
    for (const auto &t : all) {
        names.insert(t.names.begin(), t.names.end());
        groups[std::string(t.alone ? "alone-" : "inside-") + std::to_string(t.width) + "x" + std::to_string(t.height)].push_back(&t);
    }
    std::printf("%zu textures\n", all.size());
    std::filesystem::create_directories(argv[3]);
    for (const auto &[group, textures] : groups) {
        const std::uint32_t w = textures[0]->width, h = textures[0]->height, columns = std::max(1u, 2048 / w), rows = std::max(1u, 1536 / h);
        std::printf("%s: %zu\n", group.c_str(), textures.size());
        const std::size_t step = std::max<std::size_t>(1, textures.size() / (std::size_t{columns} * rows));
        std::vector<std::uint32_t> sheet(std::size_t{columns} * w * rows * h, 0xFF804080u);
        for (std::size_t i = 0; i * step < textures.size() && i < std::size_t{columns} * rows; ++i) {
            const auto pixels = textures[i * step]->pixels();
            for (std::uint32_t y = 0; y < h; ++y)
                for (std::uint32_t x = 0; x < w; ++x)
                    if (const std::uint32_t p = pixels[std::size_t{y} * w + x]; p >> 24 > 40) sheet[(i / columns * h + y) * columns * w + i % columns * w + x] = p | 0xFF000000u;
        }
        mhf::psp::textures::write_png(std::filesystem::path(argv[3]) / (group + ".png"), columns * w, rows * h, sheet.data());
    }
    for (int i = 4; i < argc; ++i) {
        int seen = 0, found = 0;
        for (const auto &f : std::filesystem::directory_iterator(argv[i])) {
            if (const std::string name = f.path().stem().string(); name.size() == 24) ++seen, found += names.contains("00000000" + name.substr(8)) || names.contains(std::string(16, '0') + name.substr(16)) || names.contains("00000000" + name.substr(8, 8) + "00000000") ? 1 : 0;
        }
        std::printf("%s: %d of %d\n", argv[i], found, seen);
        for (const auto &t : all) {
            if (t.alone) for (const auto &name : t.names) std::printf("alone %u %ux%u %s\n", t.file, t.width, t.height, name.c_str());
        }
    }
}
