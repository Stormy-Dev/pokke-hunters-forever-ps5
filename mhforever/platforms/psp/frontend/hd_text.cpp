#include "hd_text.hpp"

#include "texture_images.hpp"
#include "texture_pack.hpp"
#include "zip_archive.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <system_error>
#include <utility>

namespace mhf::psp {

namespace {
// A glyph sheet's coverage, one byte a texel: its alpha, or its grey when it has none (sheets saved as greyscale).
std::shared_ptr<const std::vector<std::uint8_t>> decode_glyph_sheet(const std::filesystem::path &path, int &width) {
    auto out = std::make_shared<std::vector<std::uint8_t>>();
    std::uint32_t w = 0, h = 0;
    std::string error;
    if (!textures::decode_coverage(path, w, h, *out, error) || w != h || w % font_glyphs::kSheetSize != 0) {
        std::fprintf(stderr, "[textures] glyph sheet %s not used: %s\n", textures::utf8(path).c_str(),
                     error.empty() ? "not square, or not a multiple of 512 wide" : error.c_str());
        return nullptr;
    }
    width = static_cast<int>(w);
    return out;
}
constexpr std::size_t kGlyphSheetsKept = 3;    // decoded sheets kept at once (16 MB each at 8x)
constexpr std::size_t kGlyphSheetsDecoding = 1; // and decoding at once
constexpr int kStrip = 40;                      // texel rows of a page drawn again at once with a sheet that arrived
constexpr int kOverhang = 2;                    // texels an HD glyph may reach out of its box
} // namespace

bool HdText::outdated(std::uint32_t address, std::uint64_t frame) const {
    const auto page = pages_.find(address & 0x1FFFFFFFu);
    return page != pages_.end() && page->second.sheets_generation != sheets_generation_ && page->second.refreshed_at != frame;
}

void HdText::poll(std::uint64_t frame) {
    bool arrived = false;
    for (auto &[block, sheet] : glyph_sheets_) {
        if (!sheet.pending.valid() || sheet.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready) continue;
        sheet.coverage = sheet.pending.get();
        if (!sheet.coverage) sheet.missing = true;
        else if (log_) std::fprintf(stderr, "[textures] glyph sheet U+%04X.. (%dx) in use\n", static_cast<unsigned>(block), sheet.width / font_glyphs::kSheetSize);
        sheet.last_use = frame;
        arrived = arrived || sheet.coverage != nullptr;
    }
    if (!arrived) return;
    ++sheets_generation_;
    std::vector<std::pair<std::uint64_t, std::uint32_t>> held;
    for (const auto &[block, sheet] : glyph_sheets_) {
        if (sheet.coverage) held.emplace_back(sheet.last_use, block);
    }
    if (held.size() <= kGlyphSheetsKept) return;
    std::sort(held.begin(), held.end());
    for (std::size_t i = 0; i + kGlyphSheetsKept < held.size(); ++i) glyph_sheets_[held[i].second].coverage.reset();
}

// The glyph from its sheet, cut to its box at the HD page's scale; null when there is no sheet for its block, or it
// is not decoded yet (asked for, the font draws the glyph meanwhile). The player's pack is looked in first.
std::shared_ptr<const HdText::SheetGlyph> HdText::sheet_glyph(const font_glyphs::Glyph &g, const std::filesystem::path *pack_folder,
                                                              std::uint64_t frame) {
    if (g.box_width <= 0 || g.box_height <= 0) return nullptr;
    if (const auto it = sheet_glyphs_.find(g.code); it != sheet_glyphs_.end()) return it->second;
    const std::uint32_t block = g.code & ~0xFFu;
    GlyphSheet &sheet = glyph_sheets_[block];
    if (sheet.missing) return nullptr;
    sheet.last_use = frame;
    if (!sheet.coverage) {
        if (sheet.pending.valid()) return nullptr; // on its way
        std::size_t decoding = 0;
        for (const auto &[b, other] : glyph_sheets_) decoding += other.pending.valid() ? 1u : 0u;
        if (decoding >= kGlyphSheetsDecoding) return nullptr; // asked again when a page is drawn again
        char name[32];
        std::snprintf(name, sizeof name, "glyphs-%04X.png", static_cast<unsigned>(block));
        std::filesystem::path path;
        std::error_code ec;
        if (pack_folder != nullptr && textures::file_there(*pack_folder / name)) path = *pack_folder / name;
        else if (!builtin_folder_.empty() && std::filesystem::exists(textures::from_utf8(builtin_folder_) / name, ec)) {
            path = textures::from_utf8(builtin_folder_) / name;
        }
        if (path.empty()) {
            sheet.missing = true;
            return nullptr;
        }
        sheet.pending = std::async(std::launch::async, [path, &width = sheet.width]() { return decode_glyph_sheet(path, width); });
        return nullptr;
    }
    // The box from the cell's pen, at the sheet's scale, resampled to the page's (copied when they are the same).
    constexpr int s = font_glyphs::kScale;
    const int n = sheet.width / font_glyphs::kSheetSize;
    const int cell = static_cast<int>(g.code & 0xFFu);
    const int sx0 = ((cell % 16) * font_glyphs::kSheetCell + font_glyphs::kSheetPenX + g.box_x) * n;
    const int sy0 = ((cell / 16) * font_glyphs::kSheetCell + font_glyphs::kSheetPenY + g.box_y) * n;
    const std::uint8_t *src = sheet.coverage->data();
    const int sw = sheet.width;
    const auto at = [&](int x, int y) -> float {
        return src[static_cast<std::size_t>(std::clamp(y, 0, sw - 1)) * static_cast<std::size_t>(sw) + static_cast<std::size_t>(std::clamp(x, 0, sw - 1))];
    };
    auto glyph = std::make_shared<SheetGlyph>();
    glyph->width = g.box_width * s;
    glyph->height = g.box_height * s;
    glyph->values.resize(static_cast<std::size_t>(glyph->width) * static_cast<std::size_t>(glyph->height));
    const bool copied = n == s && sx0 >= 0 && sy0 >= 0 && sx0 + glyph->width <= sw && sy0 + glyph->height <= sw;
    for (int y = 0; copied && y < glyph->height; ++y) {
        std::copy_n(src + static_cast<std::size_t>(sy0 + y) * static_cast<std::size_t>(sw) + static_cast<std::size_t>(sx0), glyph->width,
                    glyph->values.begin() + static_cast<std::ptrdiff_t>(y) * glyph->width);
    }
    const float step = static_cast<float>(n) / static_cast<float>(s);
    for (int y = 0; !copied && y < glyph->height; ++y) {
        for (int x = 0; x < glyph->width; ++x) {
            float v;
            if (n == s) {
                v = at(sx0 + x, sy0 + y);
            } else {
                const float fx = static_cast<float>(sx0) + (static_cast<float>(x) + 0.5f) * step - 0.5f;
                const float fy = static_cast<float>(sy0) + (static_cast<float>(y) + 0.5f) * step - 0.5f;
                const int ix = static_cast<int>(std::floor(fx)), iy = static_cast<int>(std::floor(fy));
                const float tx = fx - static_cast<float>(ix), ty = fy - static_cast<float>(iy);
                const float top = at(ix, iy) + (at(ix + 1, iy) - at(ix, iy)) * tx;
                const float bottom = at(ix, iy + 1) + (at(ix + 1, iy + 1) - at(ix, iy + 1)) * tx;
                v = top + (bottom - top) * ty;
            }
            glyph->values[static_cast<std::size_t>(y) * static_cast<std::size_t>(glyph->width) + static_cast<std::size_t>(x)] =
                static_cast<std::uint8_t>(std::clamp(v, 0.0f, 255.0f));
        }
    }
    if (sheet_glyphs_.size() > 8192) sheet_glyphs_.clear(); // a long session of Japanese text: start over
    sheet_glyphs_[g.code] = glyph;
    return glyph;
}

// The game's text pages (4-bit, palette) drawn at kScale times their size: the texture as the game has it, scaled up,
// with every glyph still in it drawn again sharp, from a glyph sheet when there is one for its block, else from the
// font at that size (the runtime drew it already). A glyph is still in the page when something other than the
// background is in its box (the game clears a cell before it reuses it).
bool HdText::draw(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, const std::vector<std::uint32_t> &pixels,
                  const std::filesystem::path *pack_folder, std::uint64_t frame, bool redraw, Update &out, bool all_rows) {
    out = {};
    if (info.format != 4 || info.width == 0 || info.height == 0 || info.width > 512 || info.height > 512) return false;
    font_glyphs::Page page;
    if (!font_glyphs::page(memory_, info.address, page)) return false;
    if (page.width != static_cast<int>(info.width) || page.height != static_cast<int>(info.height)) return false; // not that page
    constexpr int s = font_glyphs::kScale;
    const int w = static_cast<int>(info.width), h = static_cast<int>(info.height), hw = w * s, hh = h * s;
    std::array<std::uint32_t, 16> clut{};
    for (std::uint32_t i = 0; i < 16; ++i) clut[i] = ge.clut_lookup(i);
    const std::uint32_t background = clut[0];

    Page &hp = pages_[info.address & 0x1FFFFFFFu];
    hp.last_use = frame;
    out.page = &hp;
    // Where the game's page changed: all of it for a new page or another palette, else the box of the texels that
    // differ (a letter or a line), a little wider for what a glyph may reach.
    int rx0 = 0, ry0 = 0, rx1 = w, ry1 = h;
    const bool whole = redraw || hp.width != w || hp.height != h || hp.clut != clut || hp.source.size() != pixels.size();
    // The rows with anything but the background, and those the glyphs there may reach (the game may have cleared a part of one).
    int used0 = h, used1 = 0;
    for (int y = 0; y < h; ++y) {
        const std::uint32_t *row = pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        if (std::all_of(row, row + w, [&](std::uint32_t c) { return c == background; })) continue;
        used0 = std::min(used0, y);
        used1 = y + 1;
    }
    if (used1 == 0) used0 = 0;
    for (const int from = used0, end = used1; const font_glyphs::Glyph &g : page.glyphs) {
        if (g.y >= end || g.y + g.height <= from) continue;
        used0 = std::min(used0, std::max(0, g.y - kOverhang));
        used1 = std::max(used1, std::min(h, g.y + g.height + kOverhang));
    }
    if (!whole) {
        rx0 = w;
        ry0 = h;
        rx1 = 0;
        ry1 = 0;
        for (int y = 0; y < h; ++y) {
            const std::uint32_t *a = pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            const std::uint32_t *b = hp.source.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            for (int x = 0; x < w; ++x) {
                if (a[x] == b[x]) continue;
                rx0 = std::min(rx0, x);
                rx1 = std::max(rx1, x + 1);
                ry0 = std::min(ry0, y);
                ry1 = y + 1;
            }
        }
        if (rx1 <= rx0) {
            if (hp.sheets_generation == sheets_generation_) return true; // the same page
            if (hp.refreshed_at == frame) return true;
            // A glyph sheet arrived: the next strip with it, cut where no glyph is, so that none is half of each.
            if (hp.refreshing != sheets_generation_) {
                hp.refreshing = sheets_generation_;
                hp.refresh_from = 0;
            }
            rx0 = 0;
            rx1 = w;
            ry0 = std::max(hp.refresh_from, used0);
            ry1 = std::min(used1, ry0 + kStrip);
            const auto cuts = [&](int y) {
                return std::any_of(page.glyphs.begin(), page.glyphs.end(), [y](const font_glyphs::Glyph &g) { return g.y < y && y < g.y + g.height; });
            };
            if (ry1 < used1) {
                int cut = ry1;
                while (cut > ry0 && cuts(cut)) --cut;
                if (cut > ry0) ry1 = cut;
            }
            hp.refresh_from = ry1;
            if (ry1 >= used1) hp.sheets_generation = sheets_generation_;
            if (ry1 <= ry0) return true; // nothing on it any more
        } else {
            rx0 = std::max(0, rx0 - kOverhang);
            ry0 = std::max(0, ry0 - kOverhang);
            rx1 = std::min(w, rx1 + kOverhang);
            ry1 = std::min(h, ry1 + kOverhang);
        }
    }
    if (whole) {
        const std::size_t size = static_cast<std::size_t>(hw) * static_cast<std::size_t>(hh);
        if (hp.pixels == nullptr || hp.width != w || hp.height != h) hp.pixels = std::make_unique_for_overwrite<std::uint32_t[]>(size);
        hp.width = w;
        hp.height = h;
        hp.clut = clut;
        hp.sheets_generation = sheets_generation_;
        if (all_rows) {
            std::fill_n(hp.pixels.get(), used0 * s * hw, background);
            std::fill(hp.pixels.get() + used1 * s * hw, hp.pixels.get() + size, background);
        }
        ry0 = used0;
        ry1 = used1;
    }
    hp.source = pixels;
    hp.refreshed_at = frame;
    // The region in the HD page, drawn again: the game's texels scaled up, then every glyph still there over them.
    const int hx0 = rx0 * s, hy0 = ry0 * s, hx1 = rx1 * s, hy1 = ry1 * s, rw = hx1 - hx0, rh = hy1 - hy0;
    for (int y = ry0; y < ry1; ++y) {
        const std::uint32_t *row = pixels.data() + static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        std::uint32_t *first = hp.pixels.get() + static_cast<std::size_t>(y * s) * static_cast<std::size_t>(hw) + static_cast<std::size_t>(hx0);
        for (int x = rx0; x < rx1; ++x) std::fill_n(first + (x - rx0) * s, s, row[x]);
        for (int i = 1; i < s; ++i) std::copy_n(first, rw, first + static_cast<std::ptrdiff_t>(i) * hw);
    }
    // How much the glyphs cover, all zero between the calls: only the glyphs' own boxes are looked at, most of a page is empty.
    if (cover_.size() < static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh)) cover_.resize(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh));
    struct Box {
        int x0, y0, x1, y1;
    };
    std::vector<Box> boxes;
    std::vector<const font_glyphs::Glyph *> kept;
    for (const font_glyphs::Glyph &g : page.glyphs) {
        const int x0 = std::max({0, g.x, g.clip_x0}), y0 = std::max({0, g.y, g.clip_y0});
        const int x1 = std::min({w, g.x + g.width, g.clip_x1}), y1 = std::min({h, g.y + g.height, g.clip_y1});
        if (x1 + kOverhang <= rx0 || x0 - kOverhang >= rx1 || y1 + kOverhang <= ry0 || y0 - kOverhang >= ry1) continue; // does not reach the region
        bool there = false;
        for (int y = y0; y < y1 && !there; ++y) {
            for (int x = x0; x < x1; ++x) {
                if (pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)] != background) {
                    there = true;
                    break;
                }
            }
        }
        if (!there) continue;
        kept.push_back(&g);
        // Its box goes back to the background (inside the region) before it is drawn again.
        const int bx0 = std::max(x0, rx0) * s, bx1 = std::min(x1, rx1) * s;
        if (bx0 >= bx1) continue;
        for (int y = std::max(y0, ry0) * s; y < std::min(y1, ry1) * s; ++y) {
            std::fill_n(hp.pixels.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(hw) + static_cast<std::size_t>(bx0),
                        static_cast<std::size_t>(bx1 - bx0), background);
        }
    }
    for (const font_glyphs::Glyph *g : kept) {
        const int cx0 = std::max(std::max(0, g->clip_x0) * s, hx0), cy0 = std::max(std::max(0, g->clip_y0) * s, hy0);
        const int cx1 = std::min(std::min(w, g->clip_x1) * s, hx1), cy1 = std::min(std::min(h, g->clip_y1) * s, hy1);
        const auto put = [&](int left, int top, int width, int height, const std::vector<std::uint8_t> &values) {
            const Box box{std::max(left, cx0), std::max(top, cy0), std::min(left + width, cx1), std::min(top + height, cy1)};
            if (box.x0 >= box.x1 || box.y0 >= box.y1) return;
            for (int y = box.y0; y < box.y1; ++y) {
                const std::uint8_t *from = values.data() + static_cast<std::size_t>(y - top) * static_cast<std::size_t>(width) + static_cast<std::size_t>(box.x0 - left);
                std::uint8_t *to = cover_.data() + static_cast<std::size_t>(y - hy0) * static_cast<std::size_t>(rw) + static_cast<std::size_t>(box.x0 - hx0);
                for (int x = 0; x < box.x1 - box.x0; ++x) to[x] = std::max(to[x], from[x]);
            }
            boxes.push_back(box);
        };
        if (const auto glyph = sheet_glyph(*g, pack_folder, frame)) {
            // The artist's glyph, cut to its box, placed by the pen.
            const int dx0 = static_cast<int>(std::lround(static_cast<double>(g->pen_x64) * s / 64.0)) + g->box_x * s;
            const int dy0 = static_cast<int>(std::lround(static_cast<double>(g->pen_y64) * s / 64.0)) + g->box_y * s;
            put(dx0, dy0, glyph->width, glyph->height, glyph->values);
        } else if (g->hd) {
            put(g->hd_x, g->hd_y, g->hd->width, g->hd->height, g->hd->values);
        }
    }
    // Coverage to colour through the palette, as the game's 16 levels are, in between them too.
    std::array<std::uint32_t, 256> colours{};
    for (std::uint32_t c = 1; c < 256u && !boxes.empty(); ++c) {
        const float f = static_cast<float>(c) * 15.0f / 255.0f;
        const int i0 = std::min(14, static_cast<int>(f));
        const float tf = f - static_cast<float>(i0);
        for (int shift = 0; shift < 32; shift += 8) {
            const float a = static_cast<float>((clut[static_cast<std::size_t>(i0)] >> shift) & 0xFFu);
            const float b = static_cast<float>((clut[static_cast<std::size_t>(i0) + 1u] >> shift) & 0xFFu);
            colours[c] |= static_cast<std::uint32_t>(std::lround(a + (b - a) * tf)) << shift;
        }
    }
    for (const Box &box : boxes) {
        for (int y = box.y0; y < box.y1; ++y) {
            std::uint8_t *cov = cover_.data() + static_cast<std::size_t>(y - hy0) * static_cast<std::size_t>(rw) + static_cast<std::size_t>(box.x0 - hx0);
            std::uint32_t *line = hp.pixels.get() + static_cast<std::size_t>(y) * static_cast<std::size_t>(hw) + static_cast<std::size_t>(box.x0);
            for (int x = 0; x < box.x1 - box.x0; ++x) {
                if (cov[x] != 0) line[x] = colours[std::exchange(cov[x], std::uint8_t{0})]; // another glyph's box may share it
            }
        }
    }
    out.whole = whole;
    out.x = whole ? 0 : hx0;
    out.y = whole ? 0 : hy0;
    out.width = whole ? hw : rw;
    out.height = whole ? hh : rh;
    out.used_y = hy0;
    out.used_end = hy1;
    out.background = background;
    return true;
}

std::vector<std::uint32_t> HdText::trim(std::uint64_t frame, std::uint32_t keep) {
    std::vector<std::uint32_t> gone;
    if (pages_.size() <= 6) return gone;
    keep &= 0x1FFFFFFFu;
    for (auto it = pages_.begin(); it != pages_.end();) {
        if (frame - it->second.last_use > 600 && it->first != keep) {
            gone.push_back(it->first);
            it = pages_.erase(it);
        } else {
            ++it;
        }
    }
    return gone;
}

} // namespace mhf::psp
