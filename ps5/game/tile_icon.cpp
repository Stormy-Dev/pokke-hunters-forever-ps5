// SPDX-License-Identifier: GPL-3.0-or-later
#include "tile_icon.hpp"

#include "texture_pack.hpp"
#include "zip_archive.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <numbers>
#include <vector>

namespace mhf::ps5 {
namespace {

namespace fs = std::filesystem;
using psp::textures::Image;
using psp::textures::Key;
using psp::textures::Pack;

// The game's textures the two pictures stand for.
constexpr Key kBackground{0x0000000000000000ull, 0xd936989cu}, kTitle{0x091df70087057710ull, 0x0411de78u};

constexpr int kRecipe = 1; // counted up when the icon is made another way: a kept one is then made again

// Measured on pictures of 2048x1161; everything else is in proportion.
constexpr double kWide = 2048.0, kHigh = 1161.0;
constexpr double kSquareLeft = 240.0;                                      // of the background, its whole height
constexpr double kLogoLeft = 174.0, kLogoTop = 0.0, kLogoWide = 1700.0, kLogoHigh = 1080.0; // of the title picture
constexpr int kDark = 24;                                                  // the logo's black outline: no channel above this
constexpr double kLeastLogo = 0.25, kMostLogo = 0.45;                      // its part of the title picture; 0.353 where it is right
// On a square of 1024, made smaller at the end.
constexpr int kSquare = 1024, kLogoX = 12, kLogoY = 196, kLogoWidth = 1000, kShadowDrop = 10;
constexpr double kShadowBlur = 16.0, kShadow = 0.85;

using Pixel = std::array<float, 4>; // premultiplied RGBA, 0..255 and the alpha 0..1
struct Picture {
    int w = 0, h = 0;
    std::vector<Pixel> p;
    Picture(int width, int height) : w(width), h(height), p(static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {}
    Pixel &at(int x, int y) { return p[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)]; }
    [[nodiscard]] std::size_t bytes() const { return p.size() * sizeof(Pixel); }
};
struct Box {
    int x, y, w, h;
};

// What each of `to` pixels takes from `from` pixels (Lanczos, three lobes).
struct Weights {
    int first = 0;
    std::vector<float> w;
};
std::vector<Weights> weights(int from, int to) {
    const double scale = static_cast<double>(from) / to, wide = std::max(1.0, scale);
    const auto lanczos = [](double x) {
        if (std::fabs(x) < 1e-8) return 1.0;
        if (std::fabs(x) >= 3.0) return 0.0;
        const double a = std::numbers::pi * x;
        return 3.0 * std::sin(a) * std::sin(a / 3.0) / (a * a);
    };
    std::vector<Weights> all(static_cast<std::size_t>(to));
    for (int i = 0; i < to; ++i) {
        const double middle = (i + 0.5) * scale - 0.5;
        const int first = std::max(0, static_cast<int>(std::ceil(middle - 3.0 * wide))), last = std::min(from - 1, static_cast<int>(std::floor(middle + 3.0 * wide)));
        Weights &one = all[static_cast<std::size_t>(i)];
        one.first = first;
        double sum = 0.0;
        for (int k = first; k <= last; ++k) one.w.push_back(static_cast<float>(lanczos((k - middle) / wide))), sum += one.w.back();
        for (float &v : one.w) v = static_cast<float>(v / sum);
    }
    return all;
}

// `box` of a picture in another size; `pixel(x, y)` gives the picture's. `taken` is told how much memory it needed.
template <typename Source> Picture scaled(const Source &pixel, Box box, int w, int h, std::size_t &taken) {
    Picture rows(w, box.h), out(w, h);
    taken = rows.bytes() + out.bytes();
    const auto across = weights(box.w, w), down = weights(box.h, h);
    for (int y = 0; y < box.h; ++y) {
        for (int x = 0; x < w; ++x) {
            const Weights &f = across[static_cast<std::size_t>(x)];
            Pixel sum{};
            for (std::size_t k = 0; k < f.w.size(); ++k) {
                const Pixel q = pixel(box.x + f.first + static_cast<int>(k), box.y + y);
                for (std::size_t c = 0; c < 4; ++c) sum[c] += f.w[k] * q[c];
            }
            rows.at(x, y) = sum;
        }
    }
    for (int y = 0; y < h; ++y) {
        const Weights &f = down[static_cast<std::size_t>(y)];
        for (int x = 0; x < w; ++x) {
            Pixel sum{};
            for (std::size_t k = 0; k < f.w.size(); ++k) {
                const Pixel &q = rows.at(x, f.first + static_cast<int>(k));
                for (std::size_t c = 0; c < 4; ++c) sum[c] += f.w[k] * q[c];
            }
            sum[3] = std::clamp(sum[3], 0.0f, 1.0f);
            for (std::size_t c = 0; c < 3; ++c) sum[c] = std::clamp(sum[c], 0.0f, 255.0f * sum[3]);
            out.at(x, y) = sum;
        }
    }
    return out;
}

// Which pixels of the title picture are the logo: filled from the edges until its black outline comes (orange and gold stop it as well,
// where the letters break through the outline); the largest connected rest is the logo. `part`: how much of the picture that is.
std::vector<bool> cut_logo(const Image &title, double &part, std::size_t &taken) {
    const int w = static_cast<int>(title.width), h = static_cast<int>(title.height);
    const std::size_t all = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    enum : std::uint8_t { rest, outside, seen };
    std::vector<std::uint8_t> state(all, rest);
    std::vector<std::uint32_t> todo;
    const std::uint8_t *p = title.levels[0].data();
    const auto open = [&](std::size_t i) {
        const int r = p[i * 4], g = p[i * 4 + 1], b = p[i * 4 + 2];
        return (r > kDark || g > kDark || b > kDark) && r <= g + 10;
    };
    // From what is in `todo` on to all the connected ones `take` accepts. How many there were.
    const auto spread = [&](const auto &take) {
        std::size_t count = 0;
        while (!todo.empty()) {
            const std::size_t i = todo.back();
            todo.pop_back();
            ++count;
            const std::size_t x = i % static_cast<std::size_t>(w);
            if (x > 0) take(i - 1);
            if (x + 1 < static_cast<std::size_t>(w)) take(i + 1);
            if (i >= static_cast<std::size_t>(w)) take(i - static_cast<std::size_t>(w));
            if (i + static_cast<std::size_t>(w) < all) take(i + static_cast<std::size_t>(w));
        }
        return count;
    };
    const auto out = [&](std::size_t i) {
        if (state[i] == rest && open(i)) state[i] = outside, todo.push_back(static_cast<std::uint32_t>(i));
    };
    for (std::size_t x = 0; x < static_cast<std::size_t>(w); ++x) out(x), out(all - 1 - x);
    for (std::size_t y = 0; y < static_cast<std::size_t>(h); ++y) out(y * static_cast<std::size_t>(w)), out((y + 1) * static_cast<std::size_t>(w) - 1);
    static_cast<void>(spread(out));
    std::size_t most = 0, start = 0;
    for (std::size_t i = 0; i < all; ++i) {
        if (state[i] != rest) continue;
        state[i] = seen, todo.push_back(static_cast<std::uint32_t>(i));
        const std::size_t size = spread([&](std::size_t j) { if (state[j] == rest) state[j] = seen, todo.push_back(static_cast<std::uint32_t>(j)); });
        if (size > most) most = size, start = i;
    }
    std::vector<bool> logo(all);
    if (most > 0) logo[start] = true, todo.push_back(static_cast<std::uint32_t>(start));
    static_cast<void>(spread([&](std::size_t j) { if (state[j] == seen && !logo[j]) logo[j] = true, todo.push_back(static_cast<std::uint32_t>(j)); }));
    part = static_cast<double>(most) / static_cast<double>(all);
    taken = all + all / 8 + todo.capacity() * sizeof todo[0];
    return logo;
}

// The logo's coverage, blurred, in one row or column after the other.
void blur(std::vector<float> &cover) {
    const int reach = static_cast<int>(std::ceil(3.0 * kShadowBlur));
    std::vector<float> bell;
    float sum = 0.0f;
    for (int k = -reach; k <= reach; ++k) bell.push_back(static_cast<float>(std::exp(-k * k / (2.0 * kShadowBlur * kShadowBlur)))), sum += bell.back();
    for (float &v : bell) v /= sum;
    std::vector<float> line(kSquare);
    for (const int step : {1, kSquare}) {
        for (int n = 0; n < kSquare; ++n) {
            float *first = &cover[static_cast<std::size_t>(n) * static_cast<std::size_t>(step == 1 ? kSquare : 1)];
            for (int i = 0; i < kSquare; ++i) {
                float v = 0.0f;
                for (int k = std::max(-reach, -i); k <= std::min(reach, kSquare - 1 - i); ++k) v += bell[static_cast<std::size_t>(k + reach)] * first[(i + k) * step];
                line[static_cast<std::size_t>(i)] = v;
            }
            for (int i = 0; i < kSquare; ++i) first[i * step] = line[static_cast<std::size_t>(i)];
        }
    }
}

bool whole_screen(const Image &image) {
    const double w = image.width, h = image.height;
    return !image.astc && image.width >= 960 && image.width <= 8192 && image.height > 0 && std::fabs(w / h / (kWide / kHigh) - 1.0) < 0.02 && !image.levels.empty() &&
           image.levels[0].size() == static_cast<std::size_t>(image.width) * image.height * 4;
}

Box part_of(const Image &image, double x, double y, double w, double h) {
    const double sx = image.width / kWide, sy = image.height / kHigh;
    Box box{static_cast<int>(std::lround(x * sx)), static_cast<int>(std::lround(y * sy)), static_cast<int>(std::lround(w * sx)), static_cast<int>(std::lround(h * sy))};
    box.w = std::min(box.w, static_cast<int>(image.width) - box.x), box.h = std::min(box.h, static_cast<int>(image.height) - box.y);
    return box;
}

} // namespace

std::optional<Image> compose_original_icon(Image background, Image title, std::string &note) {
    if (!whole_screen(background) || !whole_screen(title)) {
        note = "the pack's pictures have another shape or size";
        return std::nullopt;
    }
    const auto pixel_of = [](const Image &image, int x, int y) { return &image.levels[0][(static_cast<std::size_t>(y) * image.width + static_cast<std::size_t>(x)) * 4]; };
    std::size_t taken = 0, most = 0;
    const std::size_t both = background.bytes() + title.bytes();
    double part = 0.0;
    std::vector<bool> logo = cut_logo(title, part, taken);
    most = both + taken;
    char text[160];
    if (part < kLeastLogo || part > kMostLogo) {
        std::snprintf(text, sizeof text, "the logo cannot be cut out of the pack's title picture (%.3f of it)", part);
        note = text;
        return std::nullopt;
    }
    const Box l = part_of(title, kLogoLeft, kLogoTop, kLogoWide, kLogoHigh);
    const Picture sign = scaled(
        [&](int x, int y) {
            if (!logo[static_cast<std::size_t>(y) * title.width + static_cast<std::size_t>(x)]) return Pixel{};
            const std::uint8_t *p = pixel_of(title, x, y);
            return Pixel{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]), 1.0f};
        },
        l, kLogoWidth, static_cast<int>(std::lround(static_cast<double>(l.h) * kLogoWidth / l.w)), taken);
    most = std::max(most, both + logo.size() / 8 + taken);
    title = {}, logo = {};
    Box b = part_of(background, kSquareLeft, 0.0, kHigh, kHigh);
    b.w = b.h = std::min(b.w, b.h);
    Picture icon = scaled(
        [&](int x, int y) {
            const std::uint8_t *p = pixel_of(background, x, y);
            return Pixel{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]), 1.0f};
        },
        b, kSquare, kSquare, taken);
    most = std::max(most, background.bytes() + sign.bytes() + taken);
    background = {};

    const auto each = [&](int drop, const auto &what) { // the logo's pixels that lie on the square, `drop` lower
        for (int y = 0; y < sign.h; ++y) {
            for (int x = 0; x < sign.w; ++x) {
                const int to_x = kLogoX + x, to_y = kLogoY + y + drop;
                if (to_x < kSquare && to_y < kSquare) what(static_cast<std::size_t>(to_y) * kSquare + static_cast<std::size_t>(to_x), sign.p[static_cast<std::size_t>(y * sign.w + x)]);
            }
        }
    };
    std::vector<float> shadow(icon.p.size());
    each(kShadowDrop, [&](std::size_t i, const Pixel &q) { shadow[i] = q[3]; });
    blur(shadow);
    for (std::size_t i = 0; i < icon.p.size(); ++i) {
        for (std::size_t c = 0; c < 3; ++c) icon.p[i][c] *= 1.0f - static_cast<float>(kShadow) * shadow[i];
    }
    each(0, [&](std::size_t i, const Pixel &q) {
        for (std::size_t c = 0; c < 3; ++c) icon.p[i][c] = q[c] + icon.p[i][c] * (1.0f - q[3]);
    });
    const Picture small = scaled([&](int x, int y) { return icon.at(x, y); }, {0, 0, kSquare, kSquare}, kTileIconSize, kTileIconSize, taken);

    Image out;
    out.width = out.height = kTileIconSize;
    out.levels.emplace_back();
    for (const Pixel &q : small.p) {
        for (std::size_t c = 0; c < 3; ++c) out.levels[0].push_back(static_cast<std::uint8_t>(std::lround(q[c])));
        out.levels[0].push_back(255);
    }
    std::snprintf(text, sizeof text, "logo %.3f of its picture, up to %zu MB", part, (most + (1u << 20) - 1) >> 20);
    note = text;
    return out;
}

namespace {

struct Pictures {
    std::unique_ptr<Pack> pack; // kept open: a ZIP file's pictures are read through it
    fs::path background, title;
};
// False when the pack is there and does not have them; nothing in `pack` when it cannot be opened.
bool find_pictures(const fs::path &file, const std::string &disc, Pictures &out) {
    std::string error;
    const fs::path folder = Pack::locate(file, disc); // as the game itself opens it
    out.pack = Pack::open(folder.empty() ? file : folder, disc, error); // `error` names the player's files
    if (!out.pack) return false;
    const auto look = [&](const Key &key, fs::path &to) {
        const auto match = out.pack->find(key);
        if (match.entry == nullptr || match.entry->keeps_original()) return false;
        to = out.pack->path_of(match.entry->image());
        return psp::textures::file_there(to);
    };
    return look(kBackground, out.background) && look(kTitle, out.title);
}

std::string contents(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
bool write_whole(const fs::path &file, const std::string &bytes) {
    const fs::path temp = file.string() + ".tmp";
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.close();
    std::error_code ec;
    if (out) fs::rename(temp, file, ec);
    if (out && !ec) return true;
    fs::remove(temp, ec);
    return false;
}

// "<size> <time> <path>", empty when it is not there.
std::string stamp(const fs::path &file) {
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    if (ec) return {};
    const auto time = fs::last_write_time(file, ec);
    if (ec) return {};
    return std::to_string(size) + " " + std::to_string(static_cast<long long>(time.time_since_epoch().count())) + " " + psp::textures::utf8(file) + "\n";
}

// original-icon.txt: what the icon is to be made from, a line for each file it was made from, and at the end the icon's size (0: there is none).
std::string wish(const fs::path &pack, const std::string &disc) { return std::to_string(kRecipe) + " " + disc + " " + psp::textures::utf8(pack) + "\n"; }

bool still_right(const std::string &text, const std::string &wanted, std::size_t &size) {
    if (!text.starts_with(wanted)) return false;
    std::size_t at = wanted.size();
    for (std::size_t end; (end = text.find('\n', at)) != std::string::npos; at = end + 1) {
        const std::string line = text.substr(at, end - at + 1);
        const std::size_t one = line.find(' '), two = one == std::string::npos ? one : line.find(' ', one + 1);
        if (two == std::string::npos) return line.starts_with("icon ") && end + 1 == text.size() && std::sscanf(line.c_str(), "icon %zu", &size) == 1;
        if (stamp(psp::textures::from_utf8(line.substr(two + 1, line.size() - two - 2))) != line) return false;
    }
    return false;
}

} // namespace

bool pack_has_icon(const fs::path &pack, const std::string &disc) {
    Pictures pictures;
    return !pack.empty() && find_pictures(pack, disc, pictures);
}

std::string original_icon(const fs::path &pack, const std::string &disc, const fs::path &keep, std::string &note) {
    const fs::path file = keep / "original-icon.png", about = keep / "original-icon.txt";
    const std::string wanted = wish(pack, disc);
    try {
        if (std::size_t size = 0; still_right(contents(about), wanted, size)) {
            if (size == 0) {
                note = "this pack gives none, as found out before";
                return {};
            }
            if (std::string kept = contents(file); kept.size() == size) {
                note = "made before";
                return kept;
            }
        }
        const auto since = std::chrono::steady_clock::now();
        Pictures pictures;
        const bool found = find_pictures(pack, disc, pictures);
        if (!pictures.pack) {
            note = "the texture pack cannot be read";
            return {};
        }
        std::error_code ec;
        std::string from; // taken before reading: files that change meanwhile are others next time
        for (const fs::path &source : fs::is_regular_file(pack, ec) ? std::vector{pack} : found ? std::vector{pictures.pack->ini(), pictures.background, pictures.title} : std::vector{pictures.pack->ini()}) {
            from += stamp(source);
        }
        std::string png;
        if (!found) {
            note = "the texture pack has no picture for the menus' background or the title";
        } else {
            Image background, title;
            std::string error;
            if (!psp::textures::decode_image(pictures.background, background, error) || !psp::textures::decode_image(pictures.title, title, error)) {
                note = "the pack's pictures cannot be read";
                return {}; // perhaps only now: not kept
            }
            if (const auto icon = compose_original_icon(std::move(background), std::move(title), note)) {
                std::vector<std::uint32_t> pixels(static_cast<std::size_t>(kTileIconSize) * kTileIconSize);
                std::copy(icon->levels[0].begin(), icon->levels[0].end(), reinterpret_cast<std::uint8_t *>(pixels.data()));
                const auto bytes = psp::textures::encode_png(kTileIconSize, kTileIconSize, pixels.data());
                png.assign(bytes.begin(), bytes.end());
                if (png.empty()) {
                    note = "the icon could not be encoded";
                    return {};
                }
            }
        }
        const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since).count();
        note += (png.empty() ? "; looked at in " : "; made in ") + std::to_string(took) + " ms";
        fs::remove(about, ec); // never with another icon than the one it is about
        if ((!png.empty() && !write_whole(file, png)) || !write_whole(about, wanted + from + "icon " + std::to_string(png.size()) + "\n")) note += "; it could not be kept";
        return png;
    } catch (const std::bad_alloc &) {
        note = "not enough memory for the pack's pictures";
    } catch (const std::exception &) { // what() may name the player's files
        note = "the texture pack cannot be read";
    }
    return {};
}

} // namespace mhf::ps5
