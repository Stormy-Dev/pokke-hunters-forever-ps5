// SPDX-License-Identifier: GPL-3.0-or-later
#include "sharp_pack.hpp"

#include "disc_textures.hpp"
#include "once_only.hpp"
#include "texture_images.hpp"

#include <map>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>

#include <pthread.h>

namespace mhf::ps5 {
namespace {

namespace fs = std::filesystem;
using namespace psp::setup;

constexpr std::uint32_t kEdge = 16;   // of what goes on past the texture's side (it repeats): no seams
constexpr std::uint32_t kTile = 256;  // larger textures go through in pieces
constexpr int kFar = 9;               // texels to each side the colours are compared over

std::uint32_t crc32(std::uint32_t crc, std::span<const std::uint8_t> bytes) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            t[i] = i;
            for (int k = 0; k < 8; ++k) t[i] = (t[i] & 1u) != 0 ? 0xEDB88320u ^ t[i] >> 1 : t[i] >> 1;
        }
        return t;
    }();
    crc = ~crc;
    for (const std::uint8_t b : bytes) crc = table[(crc ^ b) & 255u] ^ crc >> 8;
    return ~crc;
}

// A ZIP file of stored entries, written from front to back. Half a one is read again and gone on with.
class ZipWriter {
public:
    ~ZipWriter() {
        if (file_ != nullptr) std::fclose(file_);
    }
    bool open(const fs::path &path) {
        std::error_code ec;
        const std::uint64_t size = fs::file_size(path, ec);
        if (!ec) {
            std::FILE *old = std::fopen(path.c_str(), "rb");
            if (old == nullptr) return false;
            for (std::vector<std::uint8_t> head(30); end_ + 30 <= size;) {
                if (fseeko(old, static_cast<off_t>(end_), SEEK_SET) != 0 || std::fread(head.data(), 1, 30, old) != 30 || get(head, 0, 4) != 0x04034B50u) break;
                Entry e{std::string(get(head, 26, 2), '\0'), get(head, 14, 4), get(head, 18, 4), end_};
                const std::uint64_t next = end_ + 30 + e.name.size() + e.size;
                if (next > size || std::fread(e.name.data(), 1, e.name.size(), old) != e.name.size()) break;
                if (e.name == "textures.ini") break; // a whole pack of before: the list is written anew
                if (next + 30 > size) { // the last whole one: is it?
                    std::vector<std::uint8_t> bytes(e.size);
                    if (std::fread(bytes.data(), 1, bytes.size(), old) != bytes.size() || crc32(0, bytes) != e.crc) break;
                }
                entries_.push_back(std::move(e));
                end_ = next;
            }
            std::fclose(old);
            fs::resize_file(path, end_, ec);
            if (ec) return false;
        }
        file_ = std::fopen(path.c_str(), "ab");
        // Past about 1 GB in one go the console takes most of a second for a write, however small: so few and large ones. What a power cut takes from the
        // end is made again.
        if (file_ != nullptr) std::setvbuf(file_, buffer_.data(), _IOFBF, buffer_.size());
        return file_ != nullptr;
    }
    [[nodiscard]] bool has(const std::string &name) const {
        return std::any_of(entries_.begin(), entries_.end(), [&](const Entry &e) { return e.name == name; });
    }
    [[nodiscard]] std::vector<std::string> names() const {
        std::vector<std::string> out;
        for (const Entry &e : entries_) out.push_back(e.name);
        return out;
    }
    bool add(const std::string &name, std::span<const std::uint8_t> bytes) {
        Entry e{name, crc32(0, bytes), static_cast<std::uint32_t>(bytes.size()), end_};
        std::vector<std::uint8_t> head;
        put(head, 0x04034B50u, 4);
        common(head, e);
        head.insert(head.end(), name.begin(), name.end());
        if (std::fwrite(head.data(), 1, head.size(), file_) != head.size() || std::fwrite(bytes.data(), 1, bytes.size(), file_) != bytes.size()) return false;
        end_ += head.size() + bytes.size();
        entries_.push_back(std::move(e));
        return true;
    }
    bool finish() {
        std::vector<std::uint8_t> list;
        for (const Entry &e : entries_) {
            put(list, 0x02014B50u, 4);
            put(list, 20, 2);
            common(list, e);
            put(list, 0, 2 + 2 + 2);
            put(list, 0, 4);
            put(list, static_cast<std::uint32_t>(e.at), 4);
            list.insert(list.end(), e.name.begin(), e.name.end());
        }
        const auto size = static_cast<std::uint32_t>(list.size()), count = static_cast<std::uint32_t>(entries_.size());
        if (end_ + size > 0xFFFFFFF0ull || count > 0xFFFEu) return false;
        put(list, 0x06054B50u, 4);
        put(list, 0, 4);
        put(list, count, 2);
        put(list, count, 2);
        put(list, size, 4);
        put(list, static_cast<std::uint32_t>(end_), 4);
        put(list, 0, 2);
        const bool written = std::fwrite(list.data(), 1, list.size(), file_) == list.size();
        const bool closed = std::fclose(std::exchange(file_, nullptr)) == 0;
        return written && closed;
    }
    bool flush() { return std::fflush(file_) == 0; }

private:
    struct Entry {
        std::string name;
        std::uint32_t crc{}, size{};
        std::uint64_t at{};
    };
    static std::uint32_t get(const std::vector<std::uint8_t> &from, std::size_t at, int bytes) {
        std::uint32_t v = 0;
        for (int i = bytes; i-- > 0;) v = v << 8 | from[at + static_cast<std::size_t>(i)];
        return v;
    }
    static void put(std::vector<std::uint8_t> &to, std::uint64_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) to.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    }
    static void common(std::vector<std::uint8_t> &to, const Entry &e) { // what both headers have: version, flags (UTF-8), stored, a date, the sizes
        put(to, 20, 2);
        put(to, 0x0800, 2);
        put(to, 0, 2);
        put(to, 0, 2);
        put(to, 0x0021, 2);
        put(to, e.crc, 4);
        put(to, e.size, 4);
        put(to, e.size, 4);
        put(to, e.name.size(), 2);
        put(to, 0, 2);
    }
    std::vector<char> buffer_ = std::vector<char>(std::size_t{16} << 20);
    std::FILE *file_{};
    std::uint64_t end_{};
    std::vector<Entry> entries_;
};

// A texture on its way: what the network is given, and what came back so far.
struct Picture {
    std::uint32_t width{}, height{}, field_width{}, field_height{};
    bool repeats{};                                  // in the world its sides go on at the other end; a picture of the menus ends there
    std::string name;
    bool see_through{};
    std::vector<std::uint8_t> rgb, alpha;            // three bytes a texel; the alpha as a grey picture
    std::vector<std::uint8_t> large, large_alpha;    // what came back: four times as wide and high as what was given
    bool twice{};                                    // goes through two networks: eight times as wide and high in the end
    std::uint32_t grown{1};                          // what the network is given now, times the texture's size: 2 the second time
    std::vector<std::uint8_t> middle, middle_alpha;  // that, the second time
    [[nodiscard]] const std::vector<std::uint8_t> &given(bool of_alpha) const { return grown == 1 ? (of_alpha ? alpha : rgb) : (of_alpha ? middle_alpha : middle); }
    std::uint32_t left{};                            // pieces
    // Which texel of a side stands at `at` - `back`, also before its start and behind its end.
    [[nodiscard]] std::uint32_t along(std::uint32_t at, std::uint32_t back, std::uint32_t side) const {
        if (repeats) return (at + side * back - back) % side; // back: less than side * back
        return at < back ? 0 : std::min(at - back, side - 1);
    }
    [[nodiscard]] std::size_t texels() const { return std::size_t{width} * height; }
};

// Colours below what is hardly seen come from the neighbours: else the network draws an edge round everything cut out.
void spread_colours(Picture &p, const std::vector<std::uint32_t> &pixels) {
    std::vector<std::uint8_t> known(p.texels());
    for (std::size_t i = 0; i < known.size(); ++i) known[i] = (pixels[i] >> 24) > 8;
    const int w = static_cast<int>(p.width), h = static_cast<int>(p.height);
    for (int round = 0; round < 24; ++round) {
        const std::vector<std::uint8_t> before = known;
        bool more = false;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const std::size_t at = static_cast<std::size_t>(y * w + x);
                if (before[at] != 0) continue;
                int count = 0, sum[3]{};
                for (int v = std::max(0, y - 1); v <= std::min(h - 1, y + 1); ++v) {
                    for (int u = std::max(0, x - 1); u <= std::min(w - 1, x + 1); ++u) {
                        const std::size_t from = static_cast<std::size_t>(v * w + u);
                        if (before[from] == 0) continue;
                        ++count;
                        for (int c = 0; c < 3; ++c) sum[c] += p.rgb[from * 3 + static_cast<std::size_t>(c)];
                    }
                }
                more = true;
                if (count == 0) continue;
                for (int c = 0; c < 3; ++c) p.rgb[at * 3 + static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(sum[c] / count);
                known[at] = 1;
            }
        }
        if (!more) return;
    }
}

std::shared_ptr<Picture> picture_of(const DiscTexture &texture) {
    auto p = std::make_shared<Picture>();
    p->width = texture.width;
    p->height = texture.height;
    p->field_width = texture.field_width;
    p->field_height = texture.field_height;
    p->repeats = !texture.alone;
    p->name = texture.names[0] + ".jpg";
    const std::vector<std::uint32_t> pixels = texture.pixels();
    const std::uint32_t first = pixels[0] >> 24;
    p->see_through = std::any_of(pixels.begin(), pixels.end(), [&](std::uint32_t c) { return c >> 24 != first; });
    for (const std::uint32_t c : pixels) {
        for (int i = 0; i < 3; ++i) p->rgb.push_back(static_cast<std::uint8_t>(c >> (8 * i)));
        p->alpha.push_back(static_cast<std::uint8_t>(c >> 24));
    }
    if (p->see_through) spread_colours(*p, pixels);
    return p;
}

// The menus' symbols stand side by side in one picture and the game cuts them out to the texel: what grows over a straight side shows as a line at the next
// one. So a texel that is clear or solid stays so, unless it is the corner of a step: there the network rounds.
std::uint32_t kept_alpha(const Picture &p, std::uint32_t x, std::uint32_t y, std::uint32_t made) {
    const auto alpha = [&](std::uint32_t u, std::uint32_t v) { return p.alpha[std::size_t{v} * p.width + u]; };
    const std::uint8_t own = alpha(x, y);
    const bool clear = own <= 8, solid = own >= 247;
    if (p.repeats || (!clear && !solid)) return made;
    const auto other = [&](std::uint32_t u, std::uint32_t v) { return u < p.width && v < p.height && (clear ? alpha(u, v) > 8 : alpha(u, v) < 247); };
    const bool corner = (other(x - 1, y) || other(x + 1, y)) && (other(x, y - 1) || other(x, y + 1)); // (x - 1 of 0 is beyond the width)
    return corner ? made : own;
}

// Symbols that touch have the same trouble with their colours: across a straight side between two very different ones nothing runs over. Says which of a
// texel's sides are such: 1 left, 2 right, 4 above, 8 below.
std::uint8_t hard_sides(const Picture &p, std::uint32_t x, std::uint32_t y) {
    if (p.repeats || !p.see_through || x == 0 || y == 0 || x + 1 >= p.width || y + 1 >= p.height) return 0;
    const auto apart = [&](std::uint32_t ax, std::uint32_t ay, std::uint32_t bx, std::uint32_t by) {
        int most = 0;
        for (std::size_t c = 0; c < 3; ++c) most = std::max(most, std::abs(int{p.rgb[(std::size_t{ay} * p.width + ax) * 3 + c]} - int{p.rgb[(std::size_t{by} * p.width + bx) * 3 + c]}));
        return most;
    };
    std::uint8_t sides = 0;
    for (std::uint32_t i = 0; i < 4; ++i) {
        const std::uint32_t across = i < 2 ? 0 : 1, along = 1 - across; // the way along the side
        const std::uint32_t nx = i == 0 ? x - 1 : i == 1 ? x + 1 : x, ny = i == 2 ? y - 1 : i == 3 ? y + 1 : y;
        if (apart(x, y, nx, ny) < 96) continue;
        if (apart(x, y, x - across, y - along) <= 24 && apart(x, y, x + across, y + along) <= 24 && apart(nx, ny, nx - across, ny - along) <= 24 && apart(nx, ny, nx + across, ny + along) <= 24)
            sides = static_cast<std::uint8_t>(sides | 1u << i);
    }
    return sides;
}

// Seen from afar (a Gaussian of 3 texels) the picture gets the original's colours back: the network's are a little redder. What each of the texture's
// texels lacks of them, three to a texel; `size`: how many times as wide as the texture `large` is.
std::vector<float> lost_colours(const Picture &p, std::uint32_t size) {
    const std::uint32_t w = p.width, h = p.height, wide = size * w;
    std::vector<float> lost(p.texels() * 3), half(lost.size());
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::size_t at = (std::size_t{y} * w + x) * 3;
            for (std::uint32_t c = 0; c < 3; ++c) {
                std::uint32_t sum = 0;
                for (std::uint32_t v = 0; v < size; ++v) {
                    for (std::uint32_t u = 0; u < size; ++u) sum += p.large[((std::size_t{y} * size + v) * wide + x * size + u) * 3 + c];
                }
                lost[at + c] = static_cast<float>(p.rgb[at + c]) - static_cast<float>(sum) / static_cast<float>(size * size);
            }
        }
    }
    static const auto weights = [] {
        std::array<float, 2 * kFar + 1> g{};
        float all = 0;
        for (int i = -kFar; i <= kFar; ++i) all += g[static_cast<std::size_t>(i + kFar)] = std::exp(static_cast<float>(-i * i) / 18.0f);
        for (float &v : g) v /= all;
        return g;
    }();
    const auto blur = [&](const std::vector<float> &from, std::vector<float> &to, bool down) {
        const std::uint32_t side = down ? h : w;
        std::fill(to.begin(), to.end(), 0.0f);
        for (std::uint32_t y = 0; y < h; ++y) {
            for (std::uint32_t x = 0; x < w; ++x) {
                float *sum = &to[(std::size_t{y} * w + x) * 3];
                for (std::uint32_t i = 0; i < weights.size(); ++i) {
                    const std::uint32_t there = p.along((down ? y : x) + i, kFar, side);
                    const float *v = &from[(down ? std::size_t{there} * w + x : std::size_t{y} * w + there) * 3];
                    for (int c = 0; c < 3; ++c) sum[c] += weights[i] * v[c];
                }
            }
        }
    };
    blur(lost, half, false);
    blur(half, lost, true);
    return lost;
}

// Of these the four round a texel of `large`, and how much each counts.
struct Between {
    std::size_t at[4];
    float part[4];
    Between(const Picture &p, std::uint32_t size, std::uint32_t x, std::uint32_t y) {
        const auto side = [size](std::uint32_t v, std::uint32_t length) { return (static_cast<float>(v) + 0.5f) / static_cast<float>(size) - 0.5f + static_cast<float>(length); };
        const float fx = side(x, p.width), fy = side(y, p.height);
        const auto x0 = static_cast<std::uint32_t>(fx), y0 = static_cast<std::uint32_t>(fy);
        const std::size_t row0 = std::size_t{p.along(y0, p.height, p.height)} * p.width, row1 = std::size_t{p.along(y0 + 1, p.height, p.height)} * p.width;
        const std::uint32_t column0 = p.along(x0, p.width, p.width), column1 = p.along(x0 + 1, p.width, p.width);
        const float tx = fx - static_cast<float>(x0), ty = fy - static_cast<float>(y0);
        at[0] = (row0 + column0) * 3, at[1] = (row0 + column1) * 3, at[2] = (row1 + column0) * 3, at[3] = (row1 + column1) * 3;
        part[0] = (1 - tx) * (1 - ty), part[1] = tx * (1 - ty), part[2] = (1 - tx) * ty, part[3] = tx * ty;
    }
    [[nodiscard]] float of(const std::vector<float> &lost, std::uint32_t c) const { return lost[at[0] + c] * part[0] + lost[at[1] + c] * part[1] + lost[at[2] + c] * part[2] + lost[at[3] + c] * part[3]; }
};

// Between the two networks: the colours put right, then half as wide and high (Lanczos over 12 texels): the second is given twice the texture's size.
void ready_for_second(Picture &p) {
    static const auto weights = [] {
        std::array<float, 12> g{};
        float all = 0;
        for (int i = 0; i < 12; ++i) {
            const float x = (static_cast<float>(i) - 5.5f) / 2.0f * 3.14159265f;
            all += g[static_cast<std::size_t>(i)] = std::sin(x) / x * std::sin(x / 3.0f) / (x / 3.0f);
        }
        for (float &v : g) v /= all;
        return g;
    }();
    const std::uint32_t wide = 4 * p.width, high = 4 * p.height, w = wide / 2, h = high / 2;
    const auto halve = [&](const std::vector<float> &from, std::uint32_t channels) {
        std::vector<float> rows(std::size_t{w} * high * channels);
        for (std::uint32_t y = 0; y < high; ++y) {
            for (std::uint32_t x = 0; x < w; ++x) {
                for (std::uint32_t i = 0; i < 12; ++i) {
                    const std::size_t at = (std::size_t{y} * wide + p.along(2 * x + 1 + i, 6, wide)) * channels;
                    for (std::uint32_t c = 0; c < channels; ++c) rows[(std::size_t{y} * w + x) * channels + c] += weights[i] * from[at + c];
                }
            }
        }
        std::vector<float> sum(std::size_t{w} * channels);
        std::vector<std::uint8_t> to(std::size_t{w} * h * channels);
        for (std::uint32_t y = 0; y < h; ++y) {
            std::fill(sum.begin(), sum.end(), 0.0f);
            for (std::uint32_t i = 0; i < 12; ++i) {
                const float *row = &rows[std::size_t{p.along(2 * y + 1 + i, 6, high)} * w * channels];
                for (std::size_t x = 0; x < sum.size(); ++x) sum[x] += weights[i] * row[x];
            }
            for (std::size_t x = 0; x < sum.size(); ++x) to[std::size_t{y} * w * channels + x] = static_cast<std::uint8_t>(std::clamp(sum[x] + 0.5f, 0.0f, 255.0f));
        }
        return to;
    };
    const std::vector<float> lost = lost_colours(p, 4);
    std::vector<float> right(p.large.size());
    for (std::uint32_t y = 0; y < high; ++y) {
        for (std::uint32_t x = 0; x < wide; ++x) {
            const Between between(p, 4, x, y);
            const std::size_t at = (std::size_t{y} * wide + x) * 3;
            for (std::uint32_t c = 0; c < 3; ++c) right[at + c] = std::clamp(static_cast<float>(p.large[at + c]) + between.of(lost, c), 0.0f, 255.0f);
        }
    }
    p.middle = halve(right, 3);
    if (p.see_through) {
        std::vector<float> grey(p.large_alpha.size() / 3);
        for (std::size_t i = 0; i < grey.size(); ++i) grey[i] = static_cast<float>(p.large_alpha[i * 3 + 1]);
        p.middle_alpha = halve(grey, 1);
    }
    p.large.clear();
    p.large_alpha.clear();
    p.grown = 2;
}

// As a JPEG with its alpha: the console writes about 1 GB quickly, then every further picture takes it 0.8 s, and PNGs of a whole disc are 1.8 GB.
std::vector<std::uint8_t> finished(const Picture &p) {
    const std::uint32_t size = 4 * p.grown, w = p.width, h = p.height, wide = size * w;
    const std::vector<float> lost = lost_colours(p, size);
    const std::uint32_t across = size * p.field_width, down = size * p.field_height;
    std::vector<std::uint32_t> out(std::size_t{across} * down);
    std::vector<std::uint8_t> hard(p.texels());
    for (std::uint32_t y = 0; y < h; ++y) {
        for (std::uint32_t x = 0; x < w; ++x) hard[std::size_t{y} * w + x] = hard_sides(p, x, y);
    }
    for (std::uint32_t y = 0; y < size * h; ++y) {
        for (std::uint32_t x = 0; x < wide; ++x) {
            const std::size_t at = std::size_t{y} * wide + x;
            std::uint32_t colour = (p.see_through ? kept_alpha(p, x / size, y / size, p.large_alpha[at * 3 + 1]) : std::uint32_t{p.alpha[0]}) << 24;
            const std::size_t texel = std::size_t{y / size} * w + x / size;
            const std::uint32_t near_side = (x % size < size / 2 ? 1u : 2u) | (y % size < size / 2 ? 4u : 8u);
            if ((hard[texel] & near_side) != 0) {
                for (std::uint32_t c = 0; c < 3; ++c) colour |= std::uint32_t{p.rgb[texel * 3 + c]} << (8 * c);
                out[std::size_t{y} * across + x] = colour;
                continue;
            }
            const Between between(p, size, x, y);
            for (std::uint32_t c = 0; c < 3; ++c) colour |= static_cast<std::uint32_t>(std::clamp(static_cast<float>(p.large[at * 3 + c]) + between.of(lost, c) + 0.5f, 0.0f, 255.0f)) << (8 * c);
            out[std::size_t{y} * across + x] = colour;
        }
        std::fill_n(&out[std::size_t{y} * across + wide], across - wide, out[std::size_t{y} * across + wide - 1]); // the last ones go on: nothing else shines in at the side
    }
    for (std::uint32_t y = size * h; y < down; ++y) std::copy_n(&out[(std::size_t{size} * h - 1) * across], across, &out[std::size_t{y} * across]);
    return psp::textures::encode_jpeg(across, down, out.data());
}

// A piece of a picture for the network.
struct Piece {
    std::shared_ptr<Picture> of;
    bool alpha{};
    std::uint32_t x{}, y{}, width{}, height{};
};

// Threads that write the finished pictures: the graphics processor does not wait for them unless they fall far behind.
class Finisher {
public:
    Finisher(ZipWriter &zip, unsigned threads) : zip_(zip) {
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setstacksize(&attributes, 1u << 20); // the console gives 64 KB to who does not ask
        for (unsigned i = 0; i < std::max(1u, threads); ++i) {
            pthread_t thread;
            if (pthread_create(&thread, &attributes, [](void *self) -> void * { return static_cast<Finisher *>(self)->work(), nullptr; }, this) == 0) threads_.push_back(thread);
        }
        pthread_attr_destroy(&attributes);
        good_ = !threads_.empty();
    }
    ~Finisher() { static_cast<void>(end()); }
    bool give(std::shared_ptr<Picture> picture) {
        const auto start = Clock::now();
        std::unique_lock lock(mutex_);
        room_.wait(lock, [this] { return queue_.size() < 32 || !good_; });
        waited_ += Clock::now() - start;
        if (picture->twice && picture->grown == 1) ++between_;
        queue_.push_back(std::move(picture));
        wake_.notify_one();
        return good_;
    }
    bool end() { // writes what is waiting
        {
            const std::lock_guard lock(mutex_);
            ending_ = true;
        }
        wake_.notify_all();
        for (const pthread_t thread : threads_) pthread_join(thread, nullptr);
        threads_.clear();
        return good_;
    }
    // Those ready for the second network by now; `all`: waits for the ones being made ready.
    std::vector<std::shared_ptr<Picture>> ready(bool all) {
        std::unique_lock lock(mutex_);
        if (all) room_.wait(lock, [this] { return between_ == 0 || !good_; });
        return std::exchange(ready_, {});
    }
    [[nodiscard]] int error() const { return error_; }
    // Where the time went, since the last call: per picture, and how long the graphics processor stood still for it.
    std::string times() {
        const std::lock_guard lock(mutex_);
        const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
        const double each = std::max<std::size_t>(1, count_);
        char line[160];
        std::snprintf(line, sizeof line, "%zu pictures by %zu threads, each %.1f ms to finish, %.1f ms to write; %.1f s waited for them", count_, threads_.size(), ms(made_) / each, ms(written_) / each, ms(waited_) / 1000);
        count_ = 0;
        made_ = written_ = waited_ = {};
        return line;
    }

private:
    using Clock = std::chrono::steady_clock;
    void work() {
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return ending_ || !queue_.empty(); });
            if (queue_.empty()) return;
            const std::shared_ptr<Picture> picture = std::move(queue_.front());
            queue_.pop_front();
            lock.unlock();
            const auto start = Clock::now();
            if (picture->twice && picture->grown == 1) {
                ready_for_second(*picture);
                lock.lock();
                ready_.push_back(picture);
                --between_;
                room_.notify_all();
                continue;
            }
            const std::vector<std::uint8_t> file = finished(*picture);
            const auto made = Clock::now();
            bool saved = false;
            int why = 0;
            Clock::duration writing{};
            { // not under mutex_: who gives pictures does not wait for the drive
                const std::lock_guard one(zip_mutex_);
                const auto locked = Clock::now();
                errno = 0;
                saved = !file.empty() && zip_.add(picture->name, file);
                why = errno;
                writing = Clock::now() - locked;
            }
            lock.lock();
            if (good_ && !saved) good_ = false, error_ = why;
            ++count_;
            made_ += made - start;
            written_ += writing;
            room_.notify_all();
        }
    }
    ZipWriter &zip_; // under zip_mutex_
    std::mutex zip_mutex_;
    std::mutex mutex_;
    std::condition_variable wake_, room_;
    std::deque<std::shared_ptr<Picture>> queue_;
    std::vector<std::shared_ptr<Picture>> ready_;
    std::size_t between_{}; // given, but not ready for the second network yet
    std::vector<pthread_t> threads_;
    bool ending_{}, good_{true};
    int error_{};
    std::size_t count_{};
    Clock::duration made_{}, written_{}, waited_{};
};

} // namespace

SetupError make_sharp_pack(const SharpPackJob &job, const Control &control) {
    const auto say = [&](const std::string &line) {
        if (job.log) job.log("textures: " + line);
    };
    const auto not_saved = [](int why) { return why == ENOSPC ? SetupError{SetupErrorCode::no_space, {}, {}} : SetupError{SetupErrorCode::write_failed, {}, {}}; };
    control.tell(SetupStep::sharpen, 0, 1);
    std::vector<DiscTexture> textures;
    if (!read_disc_textures(job.image, job.executable, textures, [&](auto, auto) { return !control.stopped(); }))
        return control.stopped() ? stopped_error() : SetupError{SetupErrorCode::disc_unreadable, {}, {}};
    std::erase_if(textures, [](const DiscTexture &t) { return !worth_sharpening(t); });
    // Pieces of one size go through the network together.
    std::stable_sort(textures.begin(), textures.end(), [](const DiscTexture &a, const DiscTexture &b) {
        return std::tuple(!a.alone, a.width, a.height) < std::tuple(!b.alone, b.width, b.height); // the menus first: they are seen first
    });
    if (job.limit != 0 && textures.size() > job.limit) textures.resize(job.limit);

    const fs::path part = fs::path(job.file) += ".part";
    ZipWriter zip;
    if (!zip.open(part)) return not_saved(errno);
    const std::vector<std::string> before = zip.names();
    const std::unordered_set<std::string> have(before.begin(), before.end());
    std::uint64_t total = 0, done = 0;
    for (const DiscTexture &t : textures) {
        total += std::uint64_t{t.width} * t.height;
        if (have.contains(t.names[0] + ".jpg")) done += std::uint64_t{t.width} * t.height;
    }
    std::error_code ec;
    const fs::space_info space = fs::space(part.parent_path(), ec);
    if (!ec && job.limit == 0 && total != 0 && static_cast<double>(space.available) < static_cast<double>(job.upscale_first ? kSharpPackBytes : kSoftPackBytes) * static_cast<double>(total - done) / static_cast<double>(total))
        return not_saved(ENOSPC);
    say(std::to_string(textures.size()) + " to make larger, " + std::to_string(before.size()) + " of them done before");

    std::array<std::vector<Piece>, 2> lists; // for each network, all of one size
    std::vector<std::uint8_t> in, out;
    unsigned sent = 0;
    const auto begun = std::chrono::steady_clock::now();
    std::map<std::array<std::uint32_t, 3>, unsigned> runs; // for tests: how many of width, height and pictures the network was given
    std::chrono::steady_clock::duration cut{}; // spent on getting pictures ready for the network
    Finisher finisher(zip, job.threads);
    const auto send = [&](bool first) -> SetupError { // first: to the first of two networks
        std::vector<Piece> &waiting = lists[first ? 0 : 1];
        if (waiting.empty()) return {};
        const std::uint32_t w = waiting[0].width + 2 * kEdge, h = waiting[0].height + 2 * kEdge;
        in.clear();
        for (const Piece &piece : waiting) {
            const Picture &p = *piece.of;
            const std::uint32_t width = p.width * p.grown, height = p.height * p.grown;
            const std::vector<std::uint8_t> &given = p.given(piece.alpha);
            for (std::uint32_t y = 0; y < h; ++y) {
                const std::size_t row = std::size_t{p.along(piece.y + y, kEdge, height)} * width;
                for (std::uint32_t x = 0; x < w; ++x) {
                    const std::size_t from = row + p.along(piece.x + x, kEdge, width);
                    for (std::size_t c = 0; c < 3; ++c) in.push_back(given[piece.alpha ? from : from * 3 + c]);
                }
            }
        }
        if (std::getenv("MHF_SHARP_STEPS") != nullptr) ++runs[{w, h, static_cast<std::uint32_t>(waiting.size())}];
        if (!(first ? job.upscale_first : job.upscale)(in, w, h, static_cast<std::uint32_t>(waiting.size()), out)) return {SetupErrorCode::textures_failed, {}, {}};
        for (std::size_t n = 0; n < waiting.size(); ++n) {
            const Piece &piece = waiting[n];
            Picture &p = *piece.of;
            std::vector<std::uint8_t> &to = piece.alpha ? p.large_alpha : p.large;
            to.resize(p.texels() * p.grown * p.grown * 16 * 3);
            for (std::uint32_t y = 0; y < 4 * piece.height; ++y) {
                const std::uint8_t *from = &out[((n * h * 4 + y + 4 * kEdge) * std::size_t{w} * 4 + 4 * kEdge) * 3];
                std::memcpy(&to[((std::size_t{piece.y} * 4 + y) * p.width * p.grown * 4 + piece.x * 4) * 3], from, std::size_t{piece.width} * 4 * 3);
            }
            if (--p.left == 0) {
                if (!p.twice || p.grown == 2) done += p.texels();
                if (!finisher.give(piece.of)) return not_saved(finisher.error());
            }
        }
        waiting.clear();
        if (++sent % 100 == 0) say(finisher.times() + ", " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(std::exchange(cut, {})).count()) + " ms to get ready");
        control.tell(SetupStep::sharpen, done, total);
        return control.stopped() ? stopped_error() : SetupError{};
    };
    SetupError error;
    const auto add = [&](const std::shared_ptr<Picture> &picture) { // to the network it goes to next
        const bool first = picture->twice && picture->grown == 1;
        std::vector<Piece> &waiting = lists[first ? 0 : 1];
        const std::uint32_t width = picture->width * picture->grown, height = picture->height * picture->grown;
        std::vector<Piece> pieces;
        for (const bool alpha : {false, true}) {
            if (alpha && !picture->see_through) continue;
            for (std::uint32_t y = 0; y < height; y += kTile) {
                for (std::uint32_t x = 0; x < width; x += kTile) pieces.push_back({picture, alpha, x, y, std::min(kTile, width - x), std::min(kTile, height - y)});
            }
        }
        picture->left = static_cast<std::uint32_t>(pieces.size());
        for (Piece &piece : pieces) {
            const std::uint64_t each = std::uint64_t{piece.width + 2 * kEdge + 2} * (piece.height + 2 * kEdge + 2);
            if (!waiting.empty() && (waiting[0].width != piece.width || waiting[0].height != piece.height || (waiting.size() + 1) * each > job.max_texels)) error = send(first);
            if (error) return;
            waiting.push_back(std::move(piece));
        }
    };
    const auto second = [&](bool all) {
        for (const std::shared_ptr<Picture> &picture : finisher.ready(all)) {
            if (!error) add(picture);
        }
    };
    for (std::size_t i = 0; i < textures.size() && !error; ++i) {
        if (have.contains(textures[i].names[0] + ".jpg")) continue;
        const auto start = std::chrono::steady_clock::now();
        const std::shared_ptr<Picture> picture = picture_of(textures[i]);
        cut += std::chrono::steady_clock::now() - start;
        picture->twice = job.upscale_first && !once_only(textures[i].names[0]);
        add(picture);
        if (!error) second(false);
    }
    if (!error) error = send(true);
    if (!error) second(true);
    if (!error) error = send(false);
    if (!finisher.end() && !error) error = not_saved(finisher.error());
    if (error) return static_cast<void>(zip.flush()), error;

    std::string ini = "# Made on this console from your own disc, with PBRify. Do not share it: the pictures are the game's.\n[options]\nversion = 1\nhash = quick\n\n[hashes]\n";
    for (const DiscTexture &t : textures) {
        for (const std::string &name : t.names) ini += name + " = " + t.names[0] + ".jpg\n";
    }
    if (!zip.add("textures.ini", std::span(reinterpret_cast<const std::uint8_t *>(ini.data()), ini.size())) || !zip.finish()) return not_saved(errno);
    fs::rename(part, job.file, ec);
    if (ec) return not_saved(ec.value());
    say("done, " + std::to_string(fs::file_size(job.file, ec) >> 20) + " MB, " +
        std::to_string(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - begun).count()) + " s");
    for (const auto &[size, count] : runs) say("run " + std::to_string(size[0]) + " " + std::to_string(size[1]) + " " + std::to_string(size[2]) + " " + std::to_string(count));
    return {};
}

} // namespace mhf::ps5
