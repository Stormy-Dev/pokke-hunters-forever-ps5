// HD text for both GPU renderers (gl_backend.cpp, vk_backend.cpp): the pages the game draws its text from, drawn again
// at font_glyphs::kScale times their size from the glyphs sceLibFont put in them (mhf/psp/font_glyphs.hpp), or from an
// artist's glyph sheets when there is one for their block. Nothing here touches the GPU: a renderer puts the part of a
// page that changed into a texture of its own, which it keeps by the page's address.

#pragma once

#include "mhf/psp/font_glyphs.hpp"

#include "ge.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <future>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace psprecomp {
class GuestMemory;
}

namespace mhf::psp {

class HdText {
public:
    // `builtin_folder`: where MHForever's glyph sheets are (fonts/hd-text; empty: none). `log`: MHF_TEXTURE_LOG.
    HdText(const psprecomp::GuestMemory &memory, std::string builtin_folder, bool log)
        : memory_(memory), builtin_folder_(std::move(builtin_folder)), log_(log) {}

    // An HD page: the game's page as last drawn (width x height texels) and the HD one (kScale times each way).
    struct Page {
        int width{}, height{};
        std::array<std::uint32_t, 16> clut{};
        std::vector<std::uint32_t> source;
        std::unique_ptr<std::uint32_t[]> pixels; // not cleared: 16 MB for a page of 256 x 256
        std::uint64_t last_use{};
        std::uint64_t sheets_generation{}; // the sheets it is drawn with, all of it
        std::uint64_t refreshing{};        // and those it is being drawn again with, a strip at a time,
        int refresh_from{};                // from this texel row on; the last frame it was drawn in
        std::uint64_t refreshed_at{~0ull};
    };
    // What draw() did: the page (nullptr: the texture is not a text page), whether it was drawn anew as a whole (a new
    // page, another size or palette: the renderer's texture is made again at its size), and the part of the HD page that
    // changed (empty when nothing did), in its pixels. A whole page has something on the rows `used_y` to `used_end` only;
    // every pixel above and below them is `background`.
    struct Update {
        const Page *page{};
        bool whole{};
        int x{}, y{}, width{}, height{};
        int used_y{}, used_end{};
        std::uint32_t background{};
    };

    // The page at `address` is known (drawn before): it is drawn again in place for each palette, so a renderer keeps
    // one texture for it, not one per palette.
    [[nodiscard]] bool is_page(std::uint32_t address) const { return pages_.count(address & 0x1FFFFFFFu) != 0; }
    // It was drawn before a glyph sheet arrived: it is to be drawn again with it, a strip a frame: a whole page is
    // 16 MB, too much for the time of one picture. False once it had this frame's.
    [[nodiscard]] bool outdated(std::uint32_t address, std::uint64_t frame) const;

    // Draws the current texture's page (`pixels`, its texels as the game has them, width x height) at kScale times its
    // size: the game's texels scaled up, with every glyph still in it drawn again sharp. `pack_folder` (nullptr: none) is
    // looked in for glyph sheets before the built-in folder; `redraw`: the renderer has no texture for the page, so all
    // of it is drawn. `all_rows`: a whole page's rows outside its used ones are written too, for a renderer that uploads
    // them. False: not a text page (no glyph was drawn there, or not at this size).
    bool draw(const gpu::Ge &ge, const gpu::Ge::TextureInfo &info, const std::vector<std::uint32_t> &pixels,
              const std::filesystem::path *pack_folder, std::uint64_t frame, bool redraw, Update &out, bool all_rows = true);
    // Pages not drawn for 600 flips while more than six are kept (another screen's), but `keep`: forgotten, their
    // addresses returned for the renderer to let go of their textures.
    std::vector<std::uint32_t> trim(std::uint64_t frame, std::uint32_t keep);
    // Glyph sheets that finished decoding take their place (once per flip); the oldest beyond three let go.
    void poll(std::uint64_t frame);

private:
    // Glyph sheets: decoded away from the drawing thread when a glyph of their block is first wanted (the font draws it
    // meanwhile), kept as one byte a texel, a few at a time; the glyphs taken from them are kept on their own, cut to
    // their boxes at the HD page's scale.
    struct GlyphSheet {
        bool missing{};
        std::future<std::shared_ptr<const std::vector<std::uint8_t>>> pending;
        std::shared_ptr<const std::vector<std::uint8_t>> coverage; // width x width, or null when not decoded now
        int width{};
        std::uint64_t last_use{};
    };
    struct SheetGlyph {
        int width{}, height{};
        std::vector<std::uint8_t> values;
    };
    std::shared_ptr<const SheetGlyph> sheet_glyph(const font_glyphs::Glyph &g, const std::filesystem::path *pack_folder,
                                                  std::uint64_t frame);

    const psprecomp::GuestMemory &memory_;
    std::string builtin_folder_;
    bool log_;
    std::map<std::uint32_t, GlyphSheet> glyph_sheets_;
    std::unordered_map<std::uint32_t, std::shared_ptr<const SheetGlyph>> sheet_glyphs_;
    std::uint64_t sheets_generation_ = 0; // a sheet arrived: the pages are drawn again with it
    std::map<std::uint32_t, Page> pages_; // by the page's guest address
    std::vector<std::uint8_t> cover_;
};

} // namespace mhf::psp
