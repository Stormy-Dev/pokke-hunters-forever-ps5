// SPDX-License-Identifier: GPL-3.0-or-later
#include "setup_screen.hpp"

#include "setup_draw.hpp"

#include "pad_map.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <optional>
#include <system_error>
#include <thread>
#include <vector>

namespace mhf::ps5 {

void SetupButtons::update(std::uint32_t buttons, double seconds, const std::function<void(SetupButton)> &press) {
    if ((buttons & pad_bits::kIntercepted) != 0) { // the system's overlay has the controller
        before_ = 0xFFFFFFFFu;
        return;
    }
    const std::uint32_t fresh = buttons & ~before_;
    if ((fresh & pad_bits::kCross) != 0) press(SetupButton::confirm);
    else if ((fresh & pad_bits::kCircle) != 0) press(SetupButton::cancel);
    constexpr std::uint32_t kWays = pad_bits::kUp | pad_bits::kDown;
    const auto way = [&] { press((buttons & pad_bits::kUp) != 0 ? SetupButton::up : SetupButton::down); };
    if ((fresh & kWays) != 0) {
        way();
        next_ = seconds + 0.45;
    } else if ((buttons & before_ & kWays) != 0 && next_ > 0.0 && seconds >= next_) {
        way();
        next_ = seconds + 0.14;
    }
    if ((buttons & kWays) == 0) next_ = 0.0;
    before_ = buttons;
}

const SetupView &SetupPacer::show(SetupView now, double seconds) {
    const double passed = std::clamp(seconds - before_, 0.0, 0.1);
    before_ = seconds;
    if (now.cheering && !done_) done_ = seconds;
    const bool same = any_ && now.title == shown_.title && now.layout == shown_.layout && now.bar == shown_.bar;
    const bool bar_ends = now.cheering && shown_.bar && bar_ < 0.995f;
    const bool stays = any_ && !same && !answered_ && ((seconds - since_ < kPage) || bar_ends) && !(done_ && seconds - *done_ >= kPage);
    current_ = !stays || (now.bar && shown_.bar);
    if (stays) {
        // The page as it was, its bar where the work is now.
        if (shown_.bar && (now.bar || now.cheering)) shown_.fraction = now.cheering ? 1.0f : now.fraction;
    } else {
        if (!same) since_ = seconds, answered_ = false;
        if (now.bar && !shown_.bar) bar_ = 0.0f;
        shown_ = std::move(now);
        any_ = true;
    }
    if (shown_.bar) {
        if (shown_.fraction < bar_) bar_ = shown_.fraction; // begun anew
        bar_ += (shown_.fraction - bar_) * static_cast<float>(1.0 - std::exp(-passed / 0.15));
        shown_.fraction = bar_;
    }
    return shown_;
}

bool wants_disc_choice(std::uint32_t buttons) { return (buttons & pad_bits::kIntercepted) == 0 && (buttons & pad_bits::kL1) != 0; }

bool remember_disc(const std::filesystem::path &data, const std::string &disc) {
    const std::filesystem::path file = data / "disc.txt", part = data / "disc.txt.tmp";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << disc << '\n';
        out.close();
        if (!out) return false;
    }
    std::error_code ec;
    std::filesystem::rename(part, file, ec);
    return !ec;
}

namespace {

std::string shot_name(int number) {
    const std::string digits = std::to_string(number);
    return "setup-" + std::string(4 - std::min<std::size_t>(digits.size(), 4), '0') + digits + ".bmp";
}

// 960 pixels wide or a little more, each the mean of those it stands for.
bool write_small(const std::filesystem::path &file, const std::uint32_t *pixels, int width, int height) {
    const int by = std::max(1, width / 960), w = width / by, h = height / by, row = (w * 3 + 3) / 4 * 4;
    const auto size = static_cast<std::uint32_t>(row * h);
    std::vector<unsigned char> out(54 + size);
    const auto put = [&](std::size_t at, std::uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) out[at + static_cast<std::size_t>(i)] = static_cast<unsigned char>(value >> (8 * i));
    };
    out[0] = 'B', out[1] = 'M';
    put(2, 54 + size, 4), put(10, 54, 4), put(14, 40, 4), put(18, static_cast<std::uint32_t>(w), 4), put(22, static_cast<std::uint32_t>(h), 4);
    put(26, 1, 2), put(28, 24, 2), put(34, size, 4);
    for (int y = 0; y < h; ++y) {
        unsigned char *to = out.data() + 54 + static_cast<std::size_t>(h - 1 - y) * static_cast<std::size_t>(row);
        for (int x = 0; x < w; ++x) {
            std::uint32_t sum[3]{};
            for (int j = 0; j < by; ++j) {
                const std::uint32_t *from = pixels + static_cast<std::size_t>(y * by + j) * static_cast<std::size_t>(width) + x * by;
                for (int i = 0; i < by; ++i) {
                    for (int c = 0; c < 3; ++c) sum[c] += from[i] >> (8 * c) & 255u;
                }
            }
            for (int c = 0; c < 3; ++c) *to++ = static_cast<unsigned char>(sum[2 - c] / static_cast<std::uint32_t>(by * by));
        }
    }
    std::ofstream to(file, std::ios::binary | std::ios::trunc);
    to.write(reinterpret_cast<const char *>(out.data()), static_cast<std::streamsize>(out.size()));
    to.close();
    return static_cast<bool>(to);
}

} // namespace

bool run_setup_screen(SetupModel &model, const SetupArtBox &art, SetupDisplay &display, const SetupPad &pad, const std::filesystem::path &fonts,
                      const std::function<void(const std::string &)> &say, SetupWatch *watch) {
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    int width = 0, height = 0;
    bool open = display.open(width, height);
    std::optional<SetupRenderer> renderer;
    if (open) renderer.emplace(width, height, fonts);
    SetupButtons buttons;
    SetupPacer pacer;
    std::string said, page;
    double page_since = 0.0, before = 0.0, total = 0.0, drawing = 0.0;
    const auto end_page = [&](double at) {
        if (!page.empty()) watch->pages += (watch->pages.empty() ? "" : ", ") + page + " " + std::to_string(std::lround((at - page_since) * 1000.0)) + " ms";
    };
    if (watch != nullptr && watch->every > 0) { // not the last time's beside the new ones
        std::error_code ec;
        std::filesystem::create_directories(watch->folder, ec);
        for (int i = 1; i <= SetupWatch::kShots; ++i) std::filesystem::remove(watch->folder / shot_name(i), ec);
    }
    while (!model.stopped()) {
        const double now = std::chrono::duration<double>(Clock::now() - started).count();
        if (!open && model.is_finished()) break;
        const SetupView &view = pacer.show(model.view(), now);
        if (pacer.over(now)) break;
        if (pad) {
            buttons.update(pad(), now, [&](SetupButton b) {
                if (!pacer.current()) return;
                model.press(b);
                if (watch != nullptr) ++watch->presses;
                if (b == SetupButton::cancel || (b == SetupButton::confirm && !view.bar)) pacer.pressed();
            });
        }
        if (watch != nullptr && view.title != page) end_page(now), page = view.title, page_since = now;
        if (open) {
            renderer->set_art(art.get());
            const auto drawn_from = Clock::now();
            const std::uint32_t *pixels = renderer->draw(view, now).data();
            const double draw_ms = std::chrono::duration<double, std::milli>(Clock::now() - drawn_from).count();
            open = display.show(pixels, width, height);
            if (watch != nullptr) {
                if (watch->every > 0 && watch->pictures % watch->every == 0 && watch->shots < SetupWatch::kShots &&
                    write_small(watch->folder / shot_name(watch->shots + 1), pixels, width, height)) ++watch->shots;
                const double at = std::chrono::duration<double>(Clock::now() - started).count(), ms = (at - before) * 1000.0;
                before = at;
                if (watch->pictures++ == 0) {
                    watch->first_ms = ms;
                } else {
                    total += ms, drawing += draw_ms;
                    watch->longest_ms = std::max(watch->longest_ms, ms), watch->draw_longest_ms = std::max(watch->draw_longest_ms, draw_ms);
                    watch->mean_ms = total / (watch->pictures - 1), watch->draw_mean_ms = drawing / (watch->pictures - 1);
                }
            }
            if (!open) renderer.reset();
        } else {
            if (view.title != said && say) say(view.lines.empty() ? view.title : view.title + ". " + view.lines[0].text);
            said = view.title;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    if (watch != nullptr) end_page(std::chrono::duration<double>(Clock::now() - started).count());
    display.close();
    return !model.stopped();
}

} // namespace mhf::ps5
