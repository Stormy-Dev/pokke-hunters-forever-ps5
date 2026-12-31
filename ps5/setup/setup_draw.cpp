// SPDX-License-Identifier: GPL-3.0-or-later
#include "setup_draw.hpp"

#include "setup_scene.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <numbers>
#include <optional>
#include <utility>

namespace mhf::ps5 {
namespace {

using namespace setup_scene;
using overlay::Face;
using Icon = SetupView::Icon;
using Style = SetupView::Line::Style;

constexpr Color kInk{0.17f, 0.09f, 0.04f}, kDimInk{0.34f, 0.21f, 0.11f}, kRed{0.55f, 0.12f, 0.05f}, kCream{0.99f, 0.94f, 0.82f};
constexpr Color kAmber{0.96f, 0.68f, 0.22f}, kEmber{0.80f, 0.31f, 0.07f}, kBark{0.16f, 0.09f, 0.05f};

constexpr Box kStrip{110.0f, 640.0f, 1700.0f, 376.0f}, kSheet{250.0f, 186.0f, 1420.0f, 806.0f}, kSign{560.0f, 52.0f, 800.0f, 104.0f};
constexpr Box kBar{190.0f, 822.0f, 1540.0f, 40.0f};
constexpr float kStripFloor = kStrip.y + 12.0f; // what stands on the strip's upper edge
constexpr float kFigureHeight = 200.0f;

// `over` (premultiplied) on an opaque pixel.
std::uint32_t blended(std::uint32_t under, std::uint32_t over) {
    const std::uint32_t rest = 255u - (over >> 24);
    std::uint32_t out = 0xFF000000u;
    for (unsigned shift = 0; shift < 24; shift += 8) out |= std::min(255u, (over >> shift & 255u) + ((under >> shift & 255u) * rest + 127u) / 255u) << shift;
    return out;
}

} // namespace

struct SetupRenderer::Impl {
    Place place;
    overlay::Painter painter;
    Pixels scene;                // the background alone
    std::array<Pixels, 2> pages; // with the parchment and the sign: strip, sheet
    Pixels still, before, shown; // all that stands still; the same before the last change; the display's picture
    Pixels layer;
    std::shared_ptr<const SetupArt> art, coming_art;
    struct Background {
        Pixels scene;
        std::array<Pixels, 2> pages;
    };
    std::future<Background> coming;
    std::string key, title;
    int page{-1};
    std::optional<double> fading_since;
    bool moving_bar{}, moves_on{};
    std::vector<std::string> overflows;

    Impl(int width, int height, const std::filesystem::path &fonts) : place(width, height), painter(fonts) {
        scene.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
        paint_mountains(scene, place);
    }

    // ------------------------------------------------------------ drawing on a layer that then goes onto a picture
    int at_x{}, at_y{}, at_w{}, at_h{}; // the layer's place, in pixels
    void open(const Box &box) {
        at_x = std::clamp(place.px(box.x), 0, place.width - 1);
        at_y = std::clamp(place.py(box.y), 0, place.height - 1);
        at_w = std::clamp(place.px(box.x + box.w) - at_x, 1, place.width - at_x);
        at_h = std::clamp(place.py(box.y + box.h) - at_y, 1, place.height - at_y);
        painter.begin(layer, at_w, at_h, place.scale);
    }
    [[nodiscard]] float lx(float x) const { return x - (static_cast<float>(at_x) - place.left) / place.scale; }
    [[nodiscard]] float ly(float y) const { return y - (static_cast<float>(at_y) - place.top) / place.scale; }
    void close(Pixels &onto) {
        painter.end();
        for (int y = 0; y < at_h; ++y) {
            const std::uint32_t *from = layer.data() + static_cast<std::ptrdiff_t>(y) * at_w;
            std::uint32_t *to = onto.data() + place.at(at_x, at_y + y);
            for (int x = 0; x < at_w; ++x) {
                if (from[x] != 0) to[x] = blended(to[x], from[x]);
            }
        }
    }
    void text(float x, float baseline, const std::string &s, float size, Color c, Face face, float alpha = 1.0f) {
        painter.text(lx(x), ly(baseline), s, size, c, alpha, face);
    }
    void line(float x0, float y0, float x1, float y1, float width, Color c, float alpha = 1.0f) {
        painter.stroke(lx(x0), ly(y0), lx(x1), ly(y1), width, c, alpha);
    }
    void block(float x, float y, float w, float h, float radius, Color c, float alpha = 1.0f, float border = 0.0f, const Color *bottom = nullptr) {
        painter.rrect(lx(x), ly(y), w, h, radius, c, alpha, border, bottom);
    }
    void round(float x, float y, float radius, Color c, float alpha = 1.0f, float border = 0.0f) {
        block(x - radius, y - radius, 2 * radius, 2 * radius, radius, c, alpha, border);
    }

    void restore(const Box &box) {
        const int x0 = std::max(0, place.px(box.x)), x1 = std::min(place.width, place.px(box.x + box.w));
        for (int y = std::max(0, place.py(box.y)); y < std::min(place.height, place.py(box.y + box.h)); ++y) {
            std::memcpy(shown.data() + place.at(x0, y), still.data() + place.at(x0, y), static_cast<std::size_t>(std::max(0, x1 - x0)) * 4);
        }
    }

    // A text that must fit into `width`: smaller where it does not; where even that is not enough it is cut, and noted unless
    // it is a name the player gave.
    void fitted(float x, float baseline, std::string s, float size, float least, float width, Color c, Face face, bool ours = true) {
        while (size > least && painter.measure(s, size, face) > width) size -= 1.0f;
        if (painter.measure(s, size, face) > width) {
            if (ours) overflows.push_back(s);
            while (!s.empty() && painter.measure(s + "\xE2\x80\xA6", size, face) > width) {
                unsigned char last = 0;
                do { // a whole letter
                    last = static_cast<unsigned char>(s.back());
                    s.pop_back();
                } while (!s.empty() && (last & 0xC0) == 0x80);
            }
            s += "\xE2\x80\xA6";
        }
        text(x, baseline, s, size, c, face);
    }

    [[nodiscard]] std::vector<std::string> wrapped(const std::string &s, float size, Face face, float width) const {
        std::vector<std::string> lines;
        std::string current;
        for (std::size_t i = 0; i <= s.size();) {
            const std::size_t end = std::min(s.find(' ', i), s.size());
            const std::string word = s.substr(i, end - i);
            const std::string longer = current.empty() ? word : current + ' ' + word;
            if (!current.empty() && painter.measure(longer, size, face) > width) {
                lines.push_back(current);
                current = word;
            } else {
                current = longer;
            }
            i = end + 1;
        }
        if (!current.empty()) lines.push_back(current);
        return lines;
    }

    // ------------------------------------------------------------ parts
    void icon(Icon which, float x, float y) {
        round(x, y, 68.0f, kBark);
        round(x, y, 62.0f, kAmber, 1.0f, 3.0f);
        const Color c = kCream;
        switch (which) {
        case Icon::none: break;
        case Icon::search:
            round(x - 8, y - 8, 27, c, 1.0f, 7.0f);
            line(x + 13, y + 13, x + 32, y + 32, 10, c);
            break;
        case Icon::disc:
            round(x, y, 39, c);
            round(x, y, 30, kBark, 0.35f, 2.0f);
            round(x, y, 14, kBark);
            round(x, y, 6, c);
            break;
        case Icon::usb:
            block(x - 18, y - 12, 36, 50, 7, c);
            block(x - 12, y - 38, 24, 28, 3, c, 1.0f, 5.0f);
            round(x, y + 13, 7, kBark);
            break;
        case Icon::textures:
            block(x - 38, y - 30, 76, 60, 6, c, 1.0f, 6.0f);
            line(x - 26, y + 16, x - 8, y - 8, 7, c);
            line(x - 8, y - 8, x + 6, y + 8, 7, c);
            line(x + 6, y + 8, x + 13, y, 7, c);
            line(x + 13, y, x + 26, y + 16, 7, c);
            round(x + 19, y - 14, 6, c);
            break;
        case Icon::warning:
            line(x, y - 32, x, y + 8, 12, c);
            round(x, y + 29, 7.5f, c);
            break;
        case Icon::check:
            line(x - 28, y + 2, x - 8, y + 24, 11, c);
            line(x - 8, y + 24, x + 30, y - 22, 11, c);
            break;
        case Icon::question: text(x - painter.measure("?", 86, Face::title) / 2, y + 31, "?", 86, c, Face::title); break;
        }
    }

    // The buttons and what they do, ending at `right`. Returns where they begin.
    float keys(const std::vector<SetupView::Key> &all, float right, float baseline) {
        for (auto k = all.rbegin(); k != all.rend(); ++k) {
            right -= painter.measure(k->text, 32, Face::bold);
            text(right, baseline, k->text, 32, kInk, Face::bold);
            right -= 36.0f;
            round(right, baseline - 11, 23, kBark);
            if (k->shape == "\xE2\x86\x95") { // up and down
                for (const float way : {-1.0f, 1.0f}) {
                    line(right - 7, baseline - 11 + way * 5, right, baseline - 11 + way * 12, 4, kCream);
                    line(right + 7, baseline - 11 + way * 5, right, baseline - 11 + way * 12, 4, kCream);
                }
            } else {
                text(right - 0.44f * 32, baseline - 11 + 0.36f * 32, k->shape, 32, kCream, Face::bold);
            }
            right -= 23.0f + 36.0f;
        }
        return right + 36.0f;
    }

    void ornament(const Box &b) {
        for (const float way : {1.0f, -1.0f}) { // above and below
            const float y = way > 0.0f ? b.y + 26.0f : b.y + b.h - 26.0f;
            line(b.x + 44, y, b.x + b.w - 44, y, 2.5f, kRed, 0.55f);
            const int count = static_cast<int>((b.w - 120.0f) / 34.0f);
            const float first = b.x + (b.w - static_cast<float>(count) * 34.0f) / 2;
            for (int i = 0; i < count; ++i) {
                const float x = first + static_cast<float>(i) * 34.0f;
                line(x + 5, y + way * 4, x + 17, y + way * 13, 3, kRed, 0.55f);
                line(x + 17, y + way * 13, x + 29, y + way * 4, 3, kRed, 0.55f);
            }
        }
    }

    // On the strip: a page with an icon has its texts to the right of it.
    static float strip_left(const SetupView &v) { return kStrip.x + (v.icon != Icon::none ? 246.0f : 80.0f); }

    void draw_strip(const SetupView &v) {
        const Box &b = kStrip;
        const float x = strip_left(v), right = b.x + b.w - 80, baseline = b.y + 318;
        const bool with_icon = v.icon != Icon::none;
        ornament(b);
        if (with_icon) icon(v.icon, b.x + 148, b.y + 172);
        if (!v.step.empty()) text(x, b.y + 86, v.step, 32, kRed, Face::bold);
        fitted(x, with_icon ? b.y + 144 : b.y + 148, v.title, 54, 42, right - x - (v.bar || v.waiting ? 210.0f : 0.0f), kInk, Face::title);
        const float end = keys(v.keys, right, baseline);
        if (with_icon) {
            const std::vector<std::string> note = wrapped(v.note, 34, Face::semibold, right - x);
            if (note.size() > (v.left.empty() ? 2u : 1u)) overflows.push_back(v.note);
            float y = b.y + 206;
            for (const std::string &l : note) text(x, y, l, 34, kDimInk, Face::semibold), y += 44;
        } else if (painter.measure(v.note, 28, Face::semibold) <= end - x - 40) {
            fitted(x, baseline, v.note, 32, 28, end - x - 40, kDimInk, Face::semibold);
        } else {
            const std::vector<std::string> note = wrapped(v.note, 32, Face::semibold, end - x - 40); // the first where v.left is on other pages
            if (note.size() > 2 || !v.left.empty()) overflows.push_back(v.note);
            float y = baseline - 42;
            for (const std::string &l : note) text(x, y, l, 32, kDimInk, Face::semibold), y += 42;
        }
        if (v.bar) { // the groove; what fills it moves
            block(kBar.x - 7, kBar.y - 7, kBar.w + 14, kBar.h + 14, kBar.h / 2 + 7, kBark);
            const Color deep{0.10f, 0.055f, 0.03f}, light{0.30f, 0.18f, 0.10f};
            block(kBar.x, kBar.y, kBar.w, kBar.h, kBar.h / 2, deep, 1.0f, 0.0f, &light);
        }
    }

    void draw_sheet(const SetupView &v) {
        const Box &b = kSheet;
        const float left = b.x + 90, right = b.x + b.w - 90, bottom = b.y + b.h - 62;
        ornament(b);
        icon(v.icon, left + 68, b.y + 134);
        const float beside = left + 172, room = right - beside - (v.waiting ? 150.0f : 0.0f);
        if (painter.measure(v.title, 56, Face::title) <= room) {
            text(beside, b.y + 154, v.title, 56, kInk, Face::title);
        } else {
            const std::vector<std::string> lines = wrapped(v.title, 46, Face::title, room);
            if (lines.size() > 2) overflows.push_back(v.title);
            for (std::size_t i = 0; i < std::min<std::size_t>(2, lines.size()); ++i) fitted(beside, b.y + (lines.size() == 1 ? 150 : 122) + 58 * static_cast<float>(i), lines[i], 46, 36, room, kInk, Face::title);
        }

        const float end = keys(v.keys, right, bottom);
        const float limit = bottom - (v.note.empty() ? 60.0f : 72.0f);
        float y = b.y + 280;
        for (std::size_t n = 0; n < v.lines.size(); ++n) {
            const SetupView::Line &l = v.lines[n];
            const bool path = l.style == Style::path, label = l.style == Style::label, strong = l.style == Style::strong, dim = l.style == Style::dim;
            const float size = path || strong ? 40.0f : dim ? 34.0f : 38.0f;
            const Face face = path || label || strong ? Face::bold : Face::semibold;
            const float in = label || path || dim ? 44.0f : 0.0f;
            if (label) y += 12;
            if (strong && n > 0) y += 20;
            if (path && n > 0 && v.lines[n - 1].style == Style::body) y += 24;
            if (path) {
                block(left + in, y - 42, std::min(painter.measure(l.text, size, face) + 56, right - left - in), 60, 12, kBark, 0.92f);
                fitted(left + in + 28, y, l.text, size, 24, right - left - in - 56, kCream, face);
                y += 66;
                continue;
            }
            if (label) round(left + 16, y - 13, 9, kRed);
            for (const std::string &part : wrapped(l.text, size, face, right - left - in)) {
                text(left + in, y, part, size, strong ? kRed : dim ? kDimInk : kInk, face);
                y += 52;
            }
            if (label) y += 4;
        }
        if (!v.options.empty()) options(v, y - 14, left, right, limit);
        else if (y - 52 > limit) overflows.push_back("the page is too full: " + v.title);
        if (!v.note.empty()) fitted(left, bottom, v.note, 32, 26, end - left - 40, kDimInk, Face::semibold);
    }

    void options(const SetupView &v, float top, float left, float right, float limit) {
        const bool detailed = std::any_of(v.options.begin(), v.options.end(), [](const auto &o) { return !o.detail.empty(); });
        const int count = static_cast<int>(v.options.size());
        float height = detailed ? 104.0f : 80.0f, gap = 16.0f, up = 0.0f;
        // A few too many: flatter, when all of them are to be seen then.
        if (const float all = static_cast<float>(count), flat = (limit - top - (all - 1) * 10) / all; detailed && all * (height + gap) - gap > limit - top && flat >= 80) {
            up = (height - flat) / 4.5f;
            height = flat, gap = 10;
        }
        const int fit = std::max(1, static_cast<int>((limit - top + gap + 0.5f) / (height + gap)));
        const int visible = std::min(count, fit), first = std::clamp(v.selected - visible / 2, 0, count - visible);
        const float w = right - left - (visible < count ? 44.0f : 0.0f);
        for (int i = 0; i < visible; ++i) {
            const SetupView::Option &o = v.options[static_cast<std::size_t>(first + i)];
            const bool on = first + i == v.selected;
            const float y = top + static_cast<float>(i) * (height + gap), middle = y + height / 2;
            if (on) {
                const Color dark{0.40f, 0.08f, 0.03f}, bright{0.60f, 0.16f, 0.06f};
                block(left - 6, y - 6, w + 12, height + 12, 20, kAmber);
                block(left, y, w, height, 15, bright, 1.0f, 0.0f, &dark);
                if (o.box == SetupView::Option::Box::none) {
                    line(left + 30, middle - 13, left + 45, middle, 7, kAmber);
                    line(left + 45, middle, left + 30, middle + 13, 7, kAmber);
                }
            } else {
                block(left, y, w, height, 15, {0.99f, 0.93f, 0.78f}, 0.55f);
                block(left, y, w, height, 15, kDimInk, 0.75f, 3.0f);
            }
            const bool box = o.box != SetupView::Option::Box::none;
            const float in = box ? 98.0f : 74.0f;
            if (box) {
                block(left + 28, middle - 23, 46, 46, 9, on ? kAmber : kDimInk);
                block(left + 33, middle - 18, 36, 36, 5, kCream);
                if (o.box == SetupView::Option::Box::ticked) line(left + 40, middle + 1, left + 48, middle + 9, 7, kRed), line(left + 48, middle + 9, left + 62, middle - 9, 7, kRed);
            }
            fitted(left + in, o.detail.empty() ? middle + 14 : middle - 4 - up / 2, o.title, 38, 28, w - in - 36, on ? kCream : kInk, Face::bold, false);
            if (!o.detail.empty()) fitted(left + in, middle + 36 - up, o.detail, 30, 24, w - in - 36, on ? kCream : kDimInk, Face::semibold, false);
        }
        if (visible < count) { // there are more: where this part of the list is
            const float all = static_cast<float>(visible) * (height + gap) - gap, part = all * static_cast<float>(visible) / static_cast<float>(count);
            block(right - 16, top, 14, all, 7, kDimInk, 0.35f);
            block(right - 16, top + (all - part) * static_cast<float>(first) / static_cast<float>(count - visible), 14, part, 7, kRed);
        }
    }

    static Pixels page_on(const Pixels &scene, const Place &place, const Box &paper) {
        Pixels page = scene;
        paint_sign(page, place, kSign);
        paint_parchment(page, place, paper);
        return page;
    }

    void draw_still(const SetupView &v) {
        const bool sheet = v.layout == SetupView::Layout::sheet;
        const Box &paper = sheet ? kSheet : kStrip;
        Pixels &base = pages[sheet ? 1 : 0];
        if (base.empty()) {
            base = page_on(scene, place, paper);
        }
        still = base;
        overflows.clear();
        open(kSign);
        constexpr const char *kName = "Pokke Hunters Forever";
        const float x = kSign.x + (kSign.w - painter.measure(kName, 50, Face::title)) / 2;
        text(x + 2, kSign.y + 72, kName, 50, {0.06f, 0.03f, 0.01f}, Face::title, 0.8f);
        text(x, kSign.y + 69, kName, 50, {0.98f, 0.86f, 0.62f}, Face::title);
        close(still);
        open(paper);
        if (sheet) draw_sheet(v);
        else draw_strip(v);
        close(still);
    }

    // ------------------------------------------------------------ what moves
    // A porter of the game, `x` its middle, on the strip's edge: whole pixels of the original, as large as fits.
    void porter(const SetupPicture &p, float x) {
        const int size = std::max(1, static_cast<int>(kFigureHeight * place.scale) / p.height);
        const int left = place.px(x) - p.width * size / 2, top = place.py(kStripFloor) - p.height * size;
        for (int y = std::max(0, -top); y < p.height * size && top + y < place.height; ++y) {
            for (int px = std::max(0, -left); px < p.width * size && left + px < place.width; ++px) {
                const std::uint32_t c = p.pixels[static_cast<std::size_t>(y / size * p.width + px / size)];
                if (c >> 24 == 0) continue;
                std::uint32_t &to = shown[place.at(left + px, top + y)];
                to = blended(to, c);
            }
        }
    }

    // Meat turning over a fire: ours, while there is no picture of the game.
    void campfire(float x, double seconds) {
        const auto t = static_cast<float>(std::fmod(seconds, 1000.0));
        const float floor = kStripFloor;
        constexpr Color kPost{0.25f, 0.13f, 0.07f}, kBone{0.96f, 0.90f, 0.78f};
        open({x - 134, floor - 190, 268, 200});
        for (int i = 0; i < 9; ++i) {
            const float n = static_cast<float>(i) / 8.0f, sway = std::sin(t * 7.0f + static_cast<float>(i) * 1.9f);
            const float tall = (24.0f + 30.0f * noise(t * 5.0f, static_cast<float>(i) * 3.7f)) * (1.0f - std::fabs(n - 0.5f) * 1.1f);
            const float foot = x - 34 + 68 * n;
            line(foot, floor - 16, foot + sway * 5, floor - 16 - tall, 20, kEmber, 0.9f);
            line(foot, floor - 14, foot + sway * 3, floor - 14 - tall * 0.55f, 11, kAmber, 0.95f);
        }
        line(x - 48, floor - 6, x + 44, floor - 16, 13, {0.28f, 0.15f, 0.08f});
        line(x - 44, floor - 16, x + 48, floor - 6, 13, {0.36f, 0.20f, 0.10f});
        for (const float side : {-1.0f, 1.0f}) { // forked posts
            line(x + side * 104, floor - 4, x + side * 104, floor - 108, 9, kPost);
            line(x + side * 104, floor - 104, x + side * 92, floor - 126, 8, kPost);
            line(x + side * 104, floor - 104, x + side * 116, floor - 126, 8, kPost);
        }
        const float y = floor - 112, turn = t * 2.2f;
        line(x - 118, y, x + 118, y, 8, kBone);
        line(x + 118, y, x + 118, y + 16 * std::cos(turn), 7, kBone); // the handle shows that it turns
        line(x - 34, y, x + 34, y, 78, {0.38f, 0.15f, 0.06f});
        line(x - 34, y - 2, x + 34, y - 2, 68, {0.66f, 0.29f, 0.12f});
        for (int i = 0; i < 4; ++i) { // the seared stripes come round
            const float a = turn + static_cast<float>(i) * std::numbers::pi_v<float> / 2.0f;
            if (std::cos(a) > 0.05f) line(x - 26, y + 30 * std::sin(a), x + 26, y + 30 * std::sin(a), 5 * std::cos(a) + 1, {0.93f, 0.60f, 0.30f}, 0.8f);
        }
        close(shown);
    }

    void draw_dots(const Box &dots, double seconds) {
        restore(dots);
        open(dots);
        const float turn = static_cast<float>(std::fmod(seconds, 1.5) / 1.5) * 2 * std::numbers::pi_v<float>;
        for (int i = 0; i < 3; ++i) {
            const float beat = std::max(0.0f, std::sin(turn - static_cast<float>(i) * 0.9f));
            round(dots.x + 30 + static_cast<float>(i) * 40, dots.y + dots.h / 2, 8 + 6 * beat, mix(kDimInk, kRed, beat));
        }
        close(shown);
    }

    void draw_bar(float fraction, double seconds) {
        const Box percent{kStrip.x + kStrip.w - 290, kStrip.y + 92, 220, 74};
        restore(percent);
        open(percent);
        const std::string number = std::to_string(static_cast<int>(std::floor(fraction * 100.0f + 0.0005f))) + " %";
        text(kBar.x + kBar.w - painter.measure(number, 60, Face::title), kStrip.y + 148, number, 60, kRed, Face::title);
        close(shown);
        restore({kBar.x - 8, kBar.y - 8, kBar.w + 16, kBar.h + 16});
        const float w = kBar.w * fraction;
        if (w < 1.0f) return;
        open(kBar);
        const float r = std::min(kBar.h / 2, w / 2);
        block(kBar.x, kBar.y + (kBar.h / 2 - r), w, 2 * r, r, kAmber, 1.0f, 0.0f, &kEmber);
        if (w > 60.0f) {
            block(kBar.x + 16, kBar.y + 7, w - 32, 7, 3.5f, kCream, 0.45f);
            const float glint = kBar.x + static_cast<float>(std::fmod(seconds, 2.4) / 2.4) * (w + 160) - 80; // it is alive also when the bar stands
            for (int i = -12; i <= 12; ++i) {
                const float gx = glint + static_cast<float>(i) * 4;
                if (gx > kBar.x + 22 && gx < kBar.x + w - 26) painter.rect(lx(gx), ly(kBar.y + 3), 4, kBar.h - 6, kCream, 0.34f * (1.0f - std::fabs(static_cast<float>(i)) / 13.0f));
            }
        }
        close(shown);
    }

    void draw_moving(const SetupView &v, double seconds) {
        const bool strip = v.layout == SetupView::Layout::strip;
        if (v.waiting) draw_dots(strip ? Box{kStrip.x + kStrip.w - 210, kStrip.y + 94, 140, 60} : Box{kSheet.x + kSheet.w - 224, kSheet.y + 104, 140, 60}, seconds);
        if (!strip) return;
        restore({0, kStripFloor - kFigureHeight - 6, kWidth, kFigureHeight + 12});
        const float fraction = std::clamp(v.fraction, 0.0f, 1.0f);
        const float x = v.bar ? std::clamp(kBar.x + kBar.w * fraction, kBar.x + 90, kBar.x + kBar.w - 90) : kWidth / 2;
        if (art) {
            constexpr std::array<std::size_t, 4> kDance{0, 1, 2, 1};
            porter(art->porters[v.cheering ? 3 : kDance[static_cast<std::size_t>(std::fmod(seconds, 1.6) / 0.4) % 4]], x);
        } else {
            campfire(x, seconds);
        }
        if (v.bar) draw_bar(fraction, seconds);
        if (v.bar || !v.left.empty()) {
            const float left = strip_left(v), baseline = kStrip.y + (v.bar ? 272.0f : 260.0f);
            const Box where{left - 4, baseline - 34, 900, 48};
            restore(where);
            open(where);
            text(left, baseline, v.left, 34, kInk, Face::bold);
            close(shown);
        }
    }

    void take_background() {
        Background made = coming.get();
        scene = std::move(made.scene);
        pages = std::move(made.pages);
        art = std::move(coming_art);
        key.clear();
        title.clear();
    }

    void draw(const SetupView &v, double seconds) {
        if (coming.valid() && coming.wait_for(std::chrono::seconds(0)) == std::future_status::ready) take_background();
        std::string now = v.fixed_part();
        const int which = static_cast<int>(v.layout);
        if (now != key) {
            const bool first = shown.empty();
            if (!first && (v.title != title || which != page)) { // another page: a short fade. Within a page nothing waits.
                before = fading_since ? shown : still;
                fading_since = seconds;
                moves_on = v.bar && moving_bar; // from one step to the next the bar goes on through the fade
            }
            draw_still(v);
            if (first || !fading_since) shown = still;
            key = std::move(now);
            title = v.title;
            page = which;
            moving_bar = v.bar;
        }
        if (fading_since) {
            const auto t = static_cast<std::uint32_t>(std::clamp((seconds - *fading_since) / 0.3, 0.0, 1.0) * 256.0);
            if (t >= 256) {
                shown = still;
                fading_since.reset();
            } else {
                for_rows(0, place.height, [&](int y) {
                    const std::uint32_t *a = before.data() + place.at(0, y), *b = still.data() + place.at(0, y);
                    std::uint32_t *to = shown.data() + place.at(0, y);
                    for (int x = 0; x < place.width; ++x) {
                        const std::uint32_t rb = ((a[x] & 0xFF00FFu) * (256 - t) + (b[x] & 0xFF00FFu) * t) >> 8 & 0xFF00FFu;
                        const std::uint32_t g = ((a[x] >> 8 & 0xFFu) * (256 - t) + (b[x] >> 8 & 0xFFu) * t) & 0xFF00u;
                        to[x] = rb | g | 0xFF000000u;
                    }
                });
            }
        }
        if (!fading_since || moves_on) draw_moving(v, seconds);
    }
};

SetupRenderer::SetupRenderer(int width, int height, const std::filesystem::path &fonts) : impl_(std::make_unique<Impl>(width, height, fonts)) {}
SetupRenderer::~SetupRenderer() = default;

void SetupRenderer::set_art(std::shared_ptr<const SetupArt> art) {
    if (!art || art == impl_->art || art == impl_->coming_art) return;
    settle();
    impl_->coming_art = art;
    impl_->coming = std::async(std::launch::async, [place = impl_->place, art] {
        Impl::Background made;
        made.scene.resize(static_cast<std::size_t>(place.width) * static_cast<std::size_t>(place.height));
        paint_map(made.scene, place, art->map);
        made.pages = {Impl::page_on(made.scene, place, kStrip), Impl::page_on(made.scene, place, kSheet)}; // 0.16 s in 4K: not between two pictures
        return made;
    });
}

void SetupRenderer::settle() {
    if (impl_->coming.valid()) impl_->take_background();
}

const std::vector<std::uint32_t> &SetupRenderer::draw(const SetupView &view, double seconds) {
    impl_->draw(view, seconds);
    return impl_->shown;
}

const std::vector<std::string> &SetupRenderer::overflows() const { return impl_->overflows; }

} // namespace mhf::ps5
