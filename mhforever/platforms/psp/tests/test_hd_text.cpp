// HD text's pages (frontend/hd_text.hpp) against a plain drawing of them, a pixel at a time by the rule: the colour of the
// strongest glyph there; where none is, the background inside the box of a glyph still in the page, else the game's texel.
// Whole pages, pages changed in part, another palette, and a glyph sheet that arrives. No game data: the glyphs and texels are made here.
#include "check.hpp"
#include "ge.hpp"
#include "hd_text.hpp"
#include "texture_images.hpp"

#include "psprecomp/guest_memory.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace {

using mhf::psp::HdText;
namespace gpu = mhf::psp::gpu;
namespace font_glyphs = mhf::psp::font_glyphs;

constexpr std::uint32_t kPage = 0x08202000u, kClut = 0x08203000u, kList = 0x08100000u;
constexpr int kWidth = 64, kHeight = 32, s = font_glyphs::kScale;

struct Console {
    psprecomp::GuestMemory memory{32u * 1024u * 1024u};
    gpu::Ge ge{memory};
    std::array<std::uint32_t, 16> palette{};
    void load_palette(std::mt19937 &random) {
        for (auto &c : palette) c = static_cast<std::uint32_t>(random());
        std::memcpy(memory.raw_pointer(kClut, sizeof palette), palette.data(), sizeof palette);
        const std::uint32_t words[] = {(0xB0u << 24u) | (kClut & 0xFFFFF0u), (0xB1u << 24u) | ((kClut >> 8u) & 0x0F0000u),
                                       (0xC5u << 24u) | 3u | (0xFFu << 8u), (0xC4u << 24u) | 2u, 0x0Cu << 24u};
        std::memcpy(memory.raw_pointer(kList, sizeof words), words, sizeof words);
        ge.run(kList, 0, {});
    }
};

std::vector<std::uint32_t> drawn(const HdText::Update &update) {
    const auto *p = update.page->pixels.get();
    return {p, p + update.page->width * s * update.page->height * s};
}

std::vector<std::uint32_t> plain(const Console &console, const std::vector<std::uint32_t> &texels) {
    font_glyphs::Page page;
    MHF_CHECK(font_glyphs::page(console.memory, kPage, page));
    const std::uint32_t background = console.palette[0];
    std::vector<std::uint32_t> out(static_cast<std::size_t>(kWidth * s * kHeight * s));
    const auto texel = [&](int x, int y) { return texels[static_cast<std::size_t>(y * kWidth + x)]; };
    std::vector<font_glyphs::Glyph> there;
    for (const auto &g : page.glyphs) {
        bool any = false;
        for (int y = std::max({0, g.y, g.clip_y0}); y < std::min({kHeight, g.y + g.height, g.clip_y1}); ++y)
            for (int x = std::max({0, g.x, g.clip_x0}); x < std::min({kWidth, g.x + g.width, g.clip_x1}); ++x) any = any || texel(x, y) != background;
        if (any) there.push_back(g);
    }
    for (int y = 0; y < kHeight * s; ++y) {
        for (int x = 0; x < kWidth * s; ++x) {
            const int tx = x / s, ty = y / s;
            int cover = 0;
            std::uint32_t c = texel(tx, ty);
            for (const auto &g : there) {
                if (tx < g.clip_x0 || tx >= g.clip_x1 || ty < g.clip_y0 || ty >= g.clip_y1) continue;
                if (tx >= g.x && tx < g.x + g.width && ty >= g.y && ty < g.y + g.height) c = background;
                const int hx = x - g.hd_x, hy = y - g.hd_y;
                if (hx < 0 || hy < 0 || hx >= g.hd->width || hy >= g.hd->height) continue;
                cover = std::max<int>(cover, g.hd->values[static_cast<std::size_t>(hy * g.hd->width + hx)]);
            }
            if (cover != 0) {
                const float level = static_cast<float>(cover) * 15.0f / 255.0f;
                const int i = std::min(14, static_cast<int>(level));
                c = 0;
                for (int shift = 0; shift < 32; shift += 8) {
                    const float a = static_cast<float>(console.palette[static_cast<std::size_t>(i)] >> shift & 0xFFu);
                    const float b = static_cast<float>(console.palette[static_cast<std::size_t>(i) + 1u] >> shift & 0xFFu);
                    c |= static_cast<std::uint32_t>(std::lround(a + (b - a) * (level - static_cast<float>(i)))) << shift;
                }
            }
            out[static_cast<std::size_t>(y * kWidth * s + x)] = c;
        }
    }
    return out;
}

// A glyph sheet that arrives while the page is on the screen: taken in a strip at a time, never through a glyph, and the
// page ends as one drawn with the sheet from the start.
void glyph_sheet(int scale) {
    constexpr int kTall = 128;
    Console console;
    std::mt19937 random(7);
    console.load_palette(random);
    const auto folder = std::filesystem::temp_directory_path() / ("mhf-hd-text-" + std::to_string(std::random_device{}()));
    std::filesystem::create_directories(folder);
    const auto side = static_cast<std::uint32_t>(font_glyphs::kSheetSize * scale);
    std::vector<std::uint32_t> sheet(std::size_t{side} * side);
    for (auto &c : sheet) c = static_cast<std::uint32_t>(random());
    MHF_CHECK(mhf::psp::textures::write_png(folder / "glyphs-0000.png", side, side, sheet.data()));
    std::vector<std::uint32_t> texels(static_cast<std::size_t>(kWidth * kTall), console.palette[0]);
    for (int cell = 0; cell < 32; ++cell) {
        font_glyphs::Glyph g;
        g.code = 0x41u + static_cast<std::uint32_t>(cell);
        g.x = cell % 4 * 16 + 2, g.y = cell / 4 * 16 + 2;
        g.width = g.height = g.box_width = g.box_height = 12;
        g.clip_x1 = kWidth, g.clip_y1 = kTall;
        g.pen_x64 = g.x * 64, g.pen_y64 = g.y * 64;
        g.hd_x = g.x * s, g.hd_y = g.y * s;
        auto cover = std::make_shared<font_glyphs::Coverage>();
        cover->width = cover->height = 12 * s;
        cover->values.assign(static_cast<std::size_t>(cover->width * cover->height), 90);
        g.hd = cover;
        font_glyphs::placed(console.memory, kPage, kWidth, kTall, g);
        for (int y = g.y; y < g.y + 12; ++y)
            for (int x = g.x; x < g.x + 12; ++x) texels[static_cast<std::size_t>(y * kWidth + x)] = console.palette[1u + random() % 15u];
    }
    gpu::Ge::TextureInfo info{};
    info.address = kPage, info.format = 4, info.width = kWidth, info.height = kTall;
    HdText text(console.memory, folder.string(), false);
    HdText::Update update;
    MHF_CHECK(text.draw(console.ge, info, texels, nullptr, 1, true, update) && update.whole);
    const auto by_font = drawn(update);
    MHF_CHECK(!text.outdated(kPage, 2));
    for (int i = 0; i < 1000 && !text.outdated(kPage, 2); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        text.poll(2);
    }
    MHF_CHECK(text.outdated(kPage, 2));
    int strips = 0, next = 0;
    std::uint64_t frame = 3;
    for (; text.outdated(kPage, frame) && strips < 100; ++strips, ++frame) {
        MHF_CHECK(text.draw(console.ge, info, texels, nullptr, frame, false, update) && !update.whole);
        MHF_CHECK(update.width == kWidth * s && update.height > 0 && update.height <= 40 * s);
        MHF_CHECK(strips == 0 || update.y == next);
        next = update.y + update.height;
        HdText::Update again;
        MHF_CHECK(text.draw(console.ge, info, texels, nullptr, frame, false, again) && again.width == 0 && !text.outdated(kPage, frame)); // one a frame
        for (int cell = 0; cell < 8; ++cell) MHF_CHECK(next <= (cell * 16 + 2) * s || next >= (cell * 16 + 14) * s);
    }
    MHF_CHECK(strips >= 3 && strips <= 6);
    const auto by_sheet = drawn(update);
    MHF_CHECK(by_sheet != by_font);
    MHF_CHECK(text.draw(console.ge, info, texels, nullptr, frame, true, update) && update.whole);
    MHF_CHECK(drawn(update) == by_sheet);
    if (scale == s) { // the first glyph's middle, by its place in the sheet
        const int cell = 0x41, sx = (cell % 16 * font_glyphs::kSheetCell + font_glyphs::kSheetPenX) * s + 40, sy = (cell / 16 * font_glyphs::kSheetCell + font_glyphs::kSheetPenY) * s + 40;
        const float level = static_cast<float>(sheet[static_cast<std::size_t>(sy) * side + static_cast<std::size_t>(sx)] >> 24u) * 15.0f / 255.0f;
        const int i = std::min(14, static_cast<int>(level));
        const float a = static_cast<float>(console.palette[static_cast<std::size_t>(i)] & 0xFFu), b = static_cast<float>(console.palette[static_cast<std::size_t>(i) + 1u] & 0xFFu);
        const auto red = static_cast<std::uint32_t>(std::lround(a + (b - a) * (level - static_cast<float>(i))));
        MHF_CHECK((by_sheet[static_cast<std::size_t>((2 * s + 40) * kWidth * s + 2 * s + 40)] & 0xFFu) == red);
    }
    font_glyphs::forget(console.memory);
    std::error_code ec;
    std::filesystem::remove_all(folder, ec);
}

} // namespace

int main() {
    Console console;
    std::mt19937 random(20261228);
    const auto number = [&](int from, int to) { return from + static_cast<int>(random() % static_cast<unsigned>(to - from)); };
    console.load_palette(random);
    // Glyphs a cell of 16 x 16 apart, some drawn past their box and over their neighbours, some cut off by the clip.
    for (int cell = 0; cell < 8; ++cell) {
        font_glyphs::Glyph g;
        g.code = 0x41u + static_cast<std::uint32_t>(cell);
        g.x = cell % 4 * 16, g.y = cell / 4 * 16;
        g.width = number(6, 17), g.height = number(6, 17);
        g.clip_x0 = cell == 2 ? g.x + 3 : 0, g.clip_x1 = cell == 5 ? g.x + 7 : kWidth, g.clip_y1 = kHeight;
        g.hd_x = g.x * s + number(-12, 13), g.hd_y = g.y * s + number(-12, 13);
        auto cover = std::make_shared<font_glyphs::Coverage>();
        cover->width = g.width * s, cover->height = g.height * s;
        cover->values.resize(static_cast<std::size_t>(cover->width * cover->height));
        for (auto &v : cover->values) v = random() % 3u == 0 ? 0 : static_cast<std::uint8_t>(random());
        g.hd = cover;
        font_glyphs::placed(console.memory, kPage, kWidth, kHeight, g);
    }
    gpu::Ge::TextureInfo info{};
    info.address = kPage, info.format = 4, info.width = kWidth, info.height = kHeight;
    std::vector<std::uint32_t> texels(static_cast<std::size_t>(kWidth * kHeight));
    for (auto &t : texels) t = console.palette[random() % 16u];

    HdText text(console.memory, {}, false);
    HdText::Update update;
    MHF_CHECK(text.draw(console.ge, info, texels, nullptr, 1, true, update) && update.whole && update.page != nullptr);
    MHF_CHECK(drawn(update) == plain(console, texels));
    MHF_CHECK(text.draw(console.ge, info, texels, nullptr, 2, false, update) && update.width == 0); // nothing changed
    // Texels between two draws: only what is around them is drawn, and the page is what a whole drawing makes it.
    for (std::uint64_t frame = 3; frame < 40; ++frame) {
        const int x = number(0, kWidth), y = number(0, kHeight), w = number(1, 9), h = number(1, 9);
        for (int ty = y; ty < std::min(kHeight, y + h); ++ty)
            for (int tx = x; tx < std::min(kWidth, x + w); ++tx) texels[static_cast<std::size_t>(ty * kWidth + tx)] = console.palette[1u + random() % 15u];
        MHF_CHECK(text.draw(console.ge, info, texels, nullptr, frame, false, update) && !update.whole);
        MHF_CHECK(drawn(update) == plain(console, texels));
    }
    // Another palette: all of it again.
    const auto before = console.palette;
    console.load_palette(random);
    for (auto &t : texels) t = console.palette[static_cast<std::size_t>(std::find(before.begin(), before.end(), t) - before.begin())];
    MHF_CHECK(text.draw(console.ge, info, texels, nullptr, 40, false, update) && update.whole);
    MHF_CHECK(drawn(update) == plain(console, texels));

    // A page with a few used rows: the others are the background, and are only written when asked for.
    for (int y = 0; y < kHeight; ++y)
        for (int x = 0; x < kWidth; ++x)
            if (y < 18 || y > 25) texels[static_cast<std::size_t>(y * kWidth + x)] = console.palette[0];
    const auto rows = [&](const std::vector<std::uint32_t> &from, int y0, int y1) {
        return std::vector<std::uint32_t>(from.begin() + y0 * s * kWidth * s, from.begin() + y1 * s * kWidth * s);
    };
    for (const bool all_rows : {false, true}) {
        HdText other(console.memory, {}, false);
        MHF_CHECK(other.draw(console.ge, info, texels, nullptr, 1, true, update, all_rows) && update.whole);
        const int y0 = update.used_y / s, y1 = update.used_end / s;
        MHF_CHECK(y0 >= 12 && y0 <= 18 && y1 >= 26 && update.background == console.palette[0]);
        const auto expected = plain(console, texels);
        MHF_CHECK(rows(drawn(update), y0, y1) == rows(expected, y0, y1));
        const auto empty = [&](const std::vector<std::uint32_t> &part) { return std::all_of(part.begin(), part.end(), [&](std::uint32_t c) { return c == console.palette[0]; }); };
        MHF_CHECK(empty(rows(expected, 0, y0)) && empty(rows(expected, y1, kHeight)));
        if (all_rows) MHF_CHECK(drawn(update) == expected);
    }
    font_glyphs::forget(console.memory);
    glyph_sheet(1); // resampled
    glyph_sheet(s); // and copied
    return mhf::test::finish("hd_text");
}
