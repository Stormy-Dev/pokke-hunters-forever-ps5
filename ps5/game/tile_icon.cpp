// SPDX-License-Identifier: GPL-3.0-or-later
#include "tile_icon.hpp"

#include "iso9660.hpp"
#include "stb_image.h"
#include "stb_image_write.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <string>

namespace mhf::ps5 {
namespace {

constexpr int S = kTileIconSize;
// The logo in the information panel: inside its dotted border, above the text. The panel itself is a little
// transparent (alpha 208), the logo opaque.
constexpr int kLogoX = 5, kLogoY = 5, kLogoW = 145, kLogoH = 78;
constexpr float kPanelAlpha = 208.0f / 255.0f, kLogoFrom = 212.0f / 255.0f;
constexpr int kLogoWidth = 420;     // on the icon
constexpr int kLogoBottom = 44;     // pixels between the logo's bottom and the icon's
constexpr int kBackgroundLeft = 110; // of the background scaled to the icon's height: its left part has the wyvern

using Pixel = std::array<float, 4>; // premultiplied RGBA, 0..1

struct Picture {
    int w = 0, h = 0;
    std::vector<Pixel> p;
    Pixel at(int x, int y) const { return p[static_cast<std::size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)]; }
};

Picture premultiplied(const Rgba &in) {
    Picture out{in.width, in.height, std::vector<Pixel>(static_cast<std::size_t>(in.width) * in.height)};
    for (std::size_t i = 0; i < out.p.size(); ++i) {
        const float a = in.pixels[i * 4 + 3] / 255.0f;
        out.p[i] = {in.pixels[i * 4] / 255.0f * a, in.pixels[i * 4 + 1] / 255.0f * a, in.pixels[i * 4 + 2] / 255.0f * a, a};
    }
    return out;
}

// Catmull-Rom weight.
float cubic(float x) {
    x = std::fabs(x);
    if (x < 1.0f) return 1.5f * x * x * x - 2.5f * x * x + 1.0f;
    if (x < 2.0f) return -0.5f * x * x * x + 2.5f * x * x - 4.0f * x + 2.0f;
    return 0.0f;
}

// Bicubic sample at (x, y), pixel centres at +0.5.
Pixel sample(const Picture &pic, float x, float y) {
    x -= 0.5f;
    y -= 0.5f;
    const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
    Pixel sum{};
    for (int j = -1; j <= 2; ++j) {
        const float wy = cubic(y - static_cast<float>(y0 + j));
        for (int i = -1; i <= 2; ++i) {
            const float w = wy * cubic(x - static_cast<float>(x0 + i));
            const Pixel q = pic.at(x0 + i, y0 + j);
            for (int c = 0; c < 4; ++c) sum[c] += w * q[c];
        }
    }
    for (float &c : sum) c = std::clamp(c, 0.0f, 1.0f);
    for (int c = 0; c < 3; ++c) sum[c] = std::min(sum[c], sum[3]);
    return sum;
}

// The logo cut out of the panel: the panel's own alpha (and less) is nothing, the logo's edges partly covered.
Picture logo_of(const Rgba &panel) {
    Picture logo{kLogoW, kLogoH, std::vector<Pixel>(static_cast<std::size_t>(kLogoW) * kLogoH)};
    for (int y = 0; y < kLogoH; ++y) {
        for (int x = 0; x < kLogoW; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y + kLogoY) * panel.width + (x + kLogoX)) * 4;
            const float a = panel.pixels[i + 3] / 255.0f;
            const float cover = a < kLogoFrom ? 0.0f : std::min(1.0f, (a - kPanelAlpha) / 0.15f);
            logo.p[static_cast<std::size_t>(y) * kLogoW + x] = {panel.pixels[i] / 255.0f * cover, panel.pixels[i + 1] / 255.0f * cover,
                                                                panel.pixels[i + 2] / 255.0f * cover, cover};
        }
    }
    // Trimmed to what it covers.
    int left = kLogoW, right = -1, top = kLogoH, bottom = -1;
    for (int y = 0; y < kLogoH; ++y) {
        for (int x = 0; x < kLogoW; ++x) {
            if (logo.at(x, y)[3] <= 0.0f) continue;
            left = std::min(left, x), right = std::max(right, x), top = std::min(top, y), bottom = std::max(bottom, y);
        }
    }
    if (right < 0) return {};
    Picture trimmed{right - left + 1, bottom - top + 1, {}};
    for (int y = top; y <= bottom; ++y) {
        for (int x = left; x <= right; ++x) trimmed.p.push_back(logo.at(x, y));
    }
    return trimmed;
}

void over(Pixel &dst, const Pixel &src) {
    for (int c = 0; c < 4; ++c) dst[c] = src[c] + dst[c] * (1.0f - src[3]);
}

} // namespace

std::optional<Rgba> compose_tile_icon(const Rgba &background, const Rgba &panel) {
    if (background.width < 16 || background.height < 16 ||
        background.pixels.size() != static_cast<std::size_t>(background.width) * background.height * 4) {
        return std::nullopt;
    }
    const Picture bg = premultiplied(background);
    std::vector<Pixel> icon(static_cast<std::size_t>(S) * S);
    // The background scaled to the icon's height, a square of it from kBackgroundLeft (or as far right as it goes).
    const float scale = static_cast<float>(bg.h) / S;
    const float scaled_width = static_cast<float>(bg.w) / scale;
    const float left = std::clamp(static_cast<float>(kBackgroundLeft), 0.0f, std::max(0.0f, scaled_width - S));
    for (int y = 0; y < S; ++y) {
        const float dark = 0.05f + 0.60f * static_cast<float>(y) / (S - 1); // darker towards the logo
        for (int x = 0; x < S; ++x) {
            Pixel p = sample(bg, (left + x + 0.5f) * scale, (y + 0.5f) * scale);
            for (int c = 0; c < 3; ++c) p[c] *= 1.0f - dark;
            p[3] = 1.0f;
            icon[static_cast<std::size_t>(y) * S + x] = p;
        }
    }
    if (panel.width >= kLogoX + kLogoW && panel.height >= kLogoY + kLogoH &&
        panel.pixels.size() == static_cast<std::size_t>(panel.width) * panel.height * 4) {
        const Picture logo = logo_of(panel);
        if (logo.w > 0) {
            const float f = static_cast<float>(logo.w) / kLogoWidth;
            const int lh = static_cast<int>(std::lround(logo.h / f));
            const int lx = (S - kLogoWidth) / 2, ly = S - kLogoBottom - lh;
            // Its shadow: the logo's coverage, blurred (two box passes), black at half strength, a little lower.
            constexpr int kBlur = 10, kDrop = 6;
            std::vector<float> cover(static_cast<std::size_t>(S) * S, 0.0f), tmp(cover.size(), 0.0f);
            std::vector<Pixel> scaled(static_cast<std::size_t>(kLogoWidth) * lh);
            for (int y = 0; y < lh; ++y) {
                for (int x = 0; x < kLogoWidth; ++x) {
                    const Pixel q = sample(logo, (x + 0.5f) * f, (y + 0.5f) * f);
                    scaled[static_cast<std::size_t>(y) * kLogoWidth + x] = q;
                    const int sx = lx + x, sy = ly + y + kDrop;
                    if (sx >= 0 && sx < S && sy >= 0 && sy < S) cover[static_cast<std::size_t>(sy) * S + sx] = q[3];
                }
            }
            for (int pass = 0; pass < 2; ++pass) {
                for (int y = 0; y < S; ++y) {
                    for (int x = 0; x < S; ++x) {
                        float sum = 0.0f;
                        for (int k = -kBlur; k <= kBlur; ++k) sum += cover[static_cast<std::size_t>(y) * S + std::clamp(x + k, 0, S - 1)];
                        tmp[static_cast<std::size_t>(y) * S + x] = sum / (2 * kBlur + 1);
                    }
                }
                for (int y = 0; y < S; ++y) {
                    for (int x = 0; x < S; ++x) {
                        float sum = 0.0f;
                        for (int k = -kBlur; k <= kBlur; ++k) sum += tmp[static_cast<std::size_t>(std::clamp(y + k, 0, S - 1)) * S + x];
                        cover[static_cast<std::size_t>(y) * S + x] = sum / (2 * kBlur + 1);
                    }
                }
            }
            for (std::size_t i = 0; i < icon.size(); ++i) over(icon[i], {0.0f, 0.0f, 0.0f, std::min(1.0f, cover[i] * 1.6f) * 0.8f});
            for (int y = 0; y < lh; ++y) {
                for (int x = 0; x < kLogoWidth; ++x) over(icon[static_cast<std::size_t>(ly + y) * S + lx + x], scaled[static_cast<std::size_t>(y) * kLogoWidth + x]);
            }
        }
    }
    Rgba out{S, S, std::vector<std::uint8_t>(icon.size() * 4)};
    for (std::size_t i = 0; i < icon.size(); ++i) {
        for (int c = 0; c < 3; ++c) out.pixels[i * 4 + c] = static_cast<std::uint8_t>(std::lround(std::clamp(icon[i][c], 0.0f, 1.0f) * 255.0f));
        out.pixels[i * 4 + 3] = 255;
    }
    return out;
}

namespace {

std::optional<Rgba> read_png(psp::IsoImage &iso, const char *path) {
    const auto entry = iso.find(path);
    if (!entry || entry->size == 0 || entry->size > (4u << 20)) return std::nullopt;
    const std::vector<std::uint8_t> bytes = iso.read_file(*entry, 0, entry->size);
    int w = 0, h = 0, n = 0;
    stbi_uc *data = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &n, 4);
    if (data == nullptr) return std::nullopt;
    Rgba out{w, h, std::vector<std::uint8_t>(data, data + static_cast<std::size_t>(w) * h * 4)};
    stbi_image_free(data);
    return out;
}

void append(void *context, void *data, int size) {
    auto *out = static_cast<std::vector<std::uint8_t> *>(context);
    out->insert(out->end(), static_cast<const std::uint8_t *>(data), static_cast<const std::uint8_t *>(data) + size);
}

} // namespace

bool update_tile_icon(const std::filesystem::path &iso_path, const std::filesystem::path &icon_png, std::string &note) {
    std::optional<Rgba> icon;
    try {
        psp::IsoImage iso(iso_path);
        const std::optional<Rgba> background = read_png(iso, "/PSP_GAME/PIC1.PNG");
        if (!background) {
            note = "the disc has no PIC1.PNG: the package's icon stays";
            return false;
        }
        icon = compose_tile_icon(*background, read_png(iso, "/PSP_GAME/PIC0.PNG").value_or(Rgba{}));
    } catch (const std::exception &) {
        note = "the disc image cannot be read"; // what() may name the player's file
        return false;
    }
    if (!icon) {
        note = "the disc's picture is not usable";
        return false;
    }
    std::vector<std::uint8_t> png;
    if (stbi_write_png_to_func(append, &png, icon->width, icon->height, 4, icon->pixels.data(), icon->width * 4) == 0) {
        note = "the icon could not be encoded";
        return false;
    }
    std::ifstream old(icon_png, std::ios::binary);
    const std::vector<std::uint8_t> have((std::istreambuf_iterator<char>(old)), std::istreambuf_iterator<char>());
    if (have == png) {
        note = "the tile's icon is the disc's already";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(icon_png.parent_path(), ec);
    const std::filesystem::path temp = icon_png.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
        out.close();
        if (!out) {
            note = "cannot write " + temp.string();
            return false;
        }
    }
    std::filesystem::rename(temp, icon_png, ec);
    if (ec) {
        note = "cannot replace " + icon_png.string() + ": " + ec.message();
        return false;
    }
    note = "made from the disc (" + std::to_string(png.size()) + " bytes); it shows once the app is registered again";
    return true;
}

} // namespace mhf::ps5
