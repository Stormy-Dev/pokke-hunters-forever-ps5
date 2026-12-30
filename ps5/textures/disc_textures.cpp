// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc_textures.hpp"

#include "data_bin.hpp"
#include "iso9660.hpp"
#include "texture_pack.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <span>
#include <string_view>
#include <unordered_map>

namespace mhf::ps5 {
namespace {

std::uint32_t word(std::span<const std::uint8_t> bytes, std::size_t at) {
    std::uint32_t value;
    std::memcpy(&value, &bytes[at], 4);
    return value;
}

std::uint32_t wide_colour(std::uint32_t c, std::uint32_t format) { // as the PSP widens them
    const auto five = [](std::uint32_t v) { return v << 3 | v >> 2; };
    if (format == 0) return five(c & 31) | ((c >> 5 & 63) << 2 | (c >> 9 & 3)) << 8 | five(c >> 11 & 31) << 16 | 0xFF000000u;
    if (format == 1) return five(c & 31) | five(c >> 5 & 31) << 8 | five(c >> 10 & 31) << 16 | ((c & 0x8000u) != 0 ? 0xFF000000u : 0u);
    return ((c & 15) | (c >> 4 & 15) << 8 | (c >> 8 & 15) << 16 | (c >> 12 & 15) << 24) * 17u;
}

// One container (".TMH0.14", the number of images, then each: its size, 32 bytes of header with the format at +24 and the size at +28, the
// indices, then the palette: its size, ?, its format, its count, and the colours). Returns the bytes it takes, 0 when it is none.
std::size_t read_container(std::span<const std::uint8_t> bytes, std::uint32_t file, bool whole, const psp::textures::Pack &keys, std::unordered_map<std::string, std::size_t> &known,
                           std::vector<DiscTexture> &out) {
    const std::uint32_t count = word(bytes, 8);
    std::size_t at = 16;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (at + 48 > bytes.size()) return i == 0 ? 0 : at;
        const std::uint32_t size = word(bytes, at), format = word(bytes, at + 24), width = word(bytes, at + 28) & 0xFFFFu, height = word(bytes, at + 28) >> 16;
        if (size < 48 || size > bytes.size() - at) return i == 0 ? 0 : at;
        const std::size_t texels = std::size_t{width} * height * (format == 4 ? 1 : 2) / 2, palette = at + 32 + texels;
        // Whole screens and maps are not powers of two: the game has them in the next larger texture.
        const bool sides = whole ? width % (format == 4 ? 32u : 16u) == 0 && height % 8 == 0 : std::has_single_bit(width) && std::has_single_bit(height);
        const bool usual = (format == 4 || format == 5) && sides && width >= (format == 4 ? 32u : 16u) && height >= 8 && width <= 512 && height <= 512 && 32 + texels + 16 <= size;
        const std::uint32_t colours = format == 4 ? 16 : 256, kind = usual ? word(bytes, palette + 8) : 9;
        const std::uint32_t colour_bytes = colours * (kind == 3 ? 4 : 2);
        if (usual && kind <= 3 && word(bytes, palette + 12) == colours && 48 + texels + colour_bytes <= size) {
            const std::uint8_t *data = &bytes[at + 32], *clut = &bytes[palette + 16];
            const std::uint32_t field_width = std::bit_ceil(width), field_height = std::bit_ceil(height);
            psp::textures::TextureFacts facts;
            facts.width = facts.buffer_width = width;
            facts.height = height;
            facts.format = format;
            facts.dimension = static_cast<std::uint16_t>(std::countr_zero(field_width) | std::countr_zero(field_height) << 8);
            facts.clut_format_word = 0xC500FF00u | kind; // the game's own mask, for sixteen colours too
            facts.clut = clut;
            // The game always loads a kilobyte for 256 colours: of 16-bit ones that is twice what there is, and what follows in the file belongs to the key.
            const std::size_t there = bytes.size() - (palette + 16);
            facts.clut_last_bytes = facts.clut_max_bytes = format == 5 && there >= 1024 ? 1024 : colour_bytes;
            psp::textures::Key key;
            std::uint32_t covered_width = 0, covered_height = 0;
            if (keys.key_of(facts, [&](std::uint32_t, std::uint32_t wanted) { return wanted <= texels ? data : nullptr; }, key, covered_width, covered_height)) {
                DiscTexture texture{width, height, field_width, field_height, format == 5, {data, data + texels}, {}, {psp::textures::format_key(key)}, file, whole};
                for (std::uint32_t c = 0; c < colours; ++c) {
                    std::uint32_t value = 0;
                    std::memcpy(&value, clut + std::size_t{c} * colour_bytes / colours, colour_bytes / colours);
                    texture.palette.push_back(kind == 3 ? value : wide_colour(value, kind));
                }
                if (field_width != width || field_height != height) {
                    // The game's key takes in what follows the picture: known from the file as far as that goes, and for 512 rows only down to the last one drawn.
                    facts.width = field_width;
                    facts.height = field_height;
                    facts.max_seen_v = static_cast<std::uint16_t>(height);
                    const std::size_t rest = bytes.size() - (at + 32);
                    if (keys.key_of(facts, [&](std::uint32_t, std::uint32_t wanted) { return wanted <= rest ? data : nullptr; }, key, covered_width, covered_height))
                        texture.names.push_back(psp::textures::format_key(key));
                }
                // The same picture under another name is one texture with two.
                std::string same = texture.names[0].substr(16) + std::to_string(width) + 'x' + std::to_string(height);
                same.append(reinterpret_cast<const char *>(texture.palette.data()), texture.palette.size() * 4);
                if (const auto [it, first] = known.emplace(std::move(same), out.size()); first) {
                    texture.follows = facts.clut_last_bytes != colour_bytes || (format == 5 && kind != 3);
                    out.push_back(std::move(texture));
                } else {
                    out[it->second].alone |= whole;
                    for (std::string &name : texture.names) {
                        if (auto &names = out[it->second].names; std::find(names.begin(), names.end(), name) == names.end()) names.push_back(std::move(name));
                    }
                }
            }
        }
        at += size;
    }
    return at;
}

} // namespace

bool worth_sharpening(const DiscTexture &t) { return t.width >= 32 && t.height >= 32; }

std::vector<std::uint32_t> DiscTexture::pixels() const {
    std::vector<std::uint32_t> out(std::size_t{width} * height);
    const std::uint32_t stride = eight_bits ? width : width / 2;
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t byte = eight_bits ? x : x / 2;
            const std::uint8_t value = texels[std::size_t{y / 8} * stride * 8 + byte / 16 * 128 + y % 8 * 16 + byte % 16];
            out[std::size_t{y} * width + x] = palette[eight_bits ? value : x % 2 == 0 ? value & 15 : value >> 4];
        }
    }
    return out;
}

bool read_disc_textures(const std::filesystem::path &image, const std::filesystem::path &executable, std::vector<DiscTexture> &out,
                        const std::function<bool(std::uint64_t, std::uint64_t)> &go_on) {
    try {
        psp::IsoImage iso(image);
        const auto data = iso.find("/PSP_GAME/USRDIR/DATA.BIN");
        std::ifstream program(executable, std::ios::binary);
        const std::vector<std::uint8_t> code{std::istreambuf_iterator<char>(program), {}};
        if (!data || code.empty()) return false;
        const auto bin = mhfu::DataBin::open([&](std::uint64_t offset, std::size_t size) { return iso.read_file(*data, offset, size); }, data->size,
                                             mhfu::find_substitution_table_candidates(code));
        if (!bin) return false;
        const auto keys = psp::textures::Pack::keys_only();
        std::unordered_map<std::string, std::size_t> known;
        std::uint64_t done = 0;
        for (const mhfu::FileEntry &file : bin->files()) {
            if (!go_on(done++, bin->files().size())) return false;
            const std::vector<std::uint8_t> bytes = bin->read(file.id);
            constexpr std::string_view kMark = ".TMH0.14";
            for (std::size_t at = 0; at + 64 <= bytes.size();) {
                const std::size_t size = std::memcmp(&bytes[at], kMark.data(), kMark.size()) == 0 ? read_container(std::span(bytes).subspan(at), file.id, at == 0, *keys, known, out) : 0;
                at += std::max<std::size_t>(4, size & ~std::size_t{3});
            }
        }
        // Where bytes behind the palette belong to the key and are others in the game's memory than in the file, the texels alone must do: only when
        // every palette the disc has for them gives the same picture.
        std::unordered_map<std::string, int> pictures;
        for (const DiscTexture &t : out) ++pictures[t.names[0].substr(16)];
        for (DiscTexture &t : out) {
            if (const std::string data = t.names[0].substr(16); t.follows && pictures[data] == 1) t.names.push_back(std::string(16, '0') + data);
        }
        // A picture smaller than its texture goes by its palette alone, where no other picture has that: what lies behind it may be anything.
        std::unordered_map<std::string, std::vector<std::size_t>> palettes;
        for (std::size_t i = 0; i < out.size(); ++i) {
            for (const std::string &name : out[i].names) {
                auto &those = palettes[name.substr(0, 16)];
                if (those.empty() || those.back() != i) those.push_back(i);
            }
        }
        for (const auto &[palette, those] : palettes) {
            if (DiscTexture &t = out[those[0]]; those.size() == 1 && palette != std::string(16, '0') && (t.width != t.field_width || t.height != t.field_height)) t.names.push_back(palette + "00000000");
        }
        return !out.empty();
    } catch (const std::exception &) {
        return false;
    }
}

} // namespace mhf::ps5
