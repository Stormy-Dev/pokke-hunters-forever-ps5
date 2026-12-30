// SPDX-License-Identifier: GPL-3.0-or-later
// The setup screen without a console: its states and answers, its texts in both languages and whether they fit, and the
// pictures it draws. argv[1]: the folder of LiberationSans-Regular.ttf.
#include "setup_demo.hpp"
#include "setup_draw.hpp"
#include "setup_screen.hpp"

#include "pad_map.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <set>
#include <thread>

using namespace mhf::ps5;

static int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition), ++failures; \
    } while (0)

namespace {

constexpr SetupLanguage kLanguages[] = {SetupLanguage::english, SetupLanguage::german,     SetupLanguage::french, SetupLanguage::spanish, SetupLanguage::italian,
                                        SetupLanguage::portuguese, SetupLanguage::dutch, SetupLanguage::polish, SetupLanguage::russian};
static_assert(std::size(kLanguages) == static_cast<std::size_t>(SetupLanguage::count));

template <class Ready> void wait_for(Ready ready) {
    for (int i = 0; i < 10000 && !ready(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(ready());
}

void texts() {
    CHECK(setup_language(4) == SetupLanguage::german && setup_language(1) == SetupLanguage::english && setup_language(-1) == SetupLanguage::english);
    CHECK(setup_language(2) == SetupLanguage::french && setup_language(17) == SetupLanguage::portuguese && setup_language(8) == SetupLanguage::russian && setup_language(0) == SetupLanguage::english);
    for (int i = 0; i < static_cast<int>(SetupText::count); ++i) {
        for (const SetupLanguage language : kLanguages) CHECK(!setup_text(static_cast<SetupText>(i), language).empty());
        const auto english = setup_text(static_cast<SetupText>(i), SetupLanguage::english);
        for (const SetupLanguage language : kLanguages) {
            const auto other = setup_text(static_cast<SetupText>(i), language);
            for (const char *hole : {"{0}", "{1}"}) CHECK((english.find(hole) == std::string_view::npos) == (other.find(hole) == std::string_view::npos));
        }
    }
    std::set<std::string_view> seen;
    for (const SetupErrorCode code : mhf::psp::setup::kSetupErrorCodes) {
        const auto english = setup_error_text(code, SetupLanguage::english), german = setup_error_text(code, SetupLanguage::german);
        const bool shown = code != SetupErrorCode::stopped;
        for (const SetupLanguage language : kLanguages) CHECK(setup_error_text(code, language).what.empty() != shown && setup_error_text(code, language).todo.empty() != shown);
        if (shown == english.what.empty() || shown == english.todo.empty() || shown == german.what.empty() || shown == german.todo.empty()) {
            std::printf("no text for %s\n", mhf::psp::setup::name_of(code));
            ++failures;
        }
        if (shown) CHECK(english.what != german.what && english.todo != german.todo && seen.insert(english.what).second);
    }
    CHECK(setup_size(924'600'000, SetupLanguage::english) == "925 MB" && setup_size(1'310'000'000, SetupLanguage::german) == "1,4 GB" && setup_size(1, SetupLanguage::english) == "1 MB");
    CHECK(setup_text(SetupText::step_of, SetupLanguage::german, "3", "6") == "Schritt 3 von 6");
}

void one_disc_needs_no_button() {
    double now = 0.0;
    SetupModel m(SetupLanguage::english, [&now] { return now; });
    CHECK(m.view().waiting && !m.view().bar);
    m.begin(false);
    float before = -1.0f;
    for (const SetupStep step : {SetupStep::check_disc, SetupStep::decrypt, SetupStep::extract, SetupStep::analyse, SetupStep::translate, SetupStep::write}) {
        for (std::uint64_t i = 0; i <= 10; ++i) {
            m.progress({step, i, 10, {}});
            const SetupView v = m.view();
            CHECK(v.bar && v.options.empty() && v.fraction >= before && v.fraction <= 1.0f);
            before = v.fraction;
        }
    }
    CHECK(before > 0.999f && m.view().step == "Step 6 of 6");
    m.progress({SetupStep::analyse, 0, 10, {}}); // a late report does not turn the bar back
    CHECK(m.view().fraction > 0.999f);
    m.progress({SetupStep::done, 0, 0, {}});
    CHECK(m.is_finished() && m.view().cheering && !m.stopped());
}

void time_left() {
    double now = 0.0;
    SetupModel m(SetupLanguage::english, [&now] { return now; });
    const std::string unknown(setup_text(SetupText::a_moment, SetupLanguage::english));
    m.begin(false);
    m.progress({SetupStep::analyse, 0, 100, {}});
    now = 4.9;
    CHECK(m.view().left.empty()); // perhaps it is over in a moment
    now = 5.1;
    CHECK(m.view().left == unknown);
    for (std::uint64_t i = 0; i <= 50; ++i, now += 0.5) m.progress({SetupStep::analyse, i, 100, {}});
    CHECK(m.view().left == unknown); // long steps are still to come: nothing is measured of them
    for (std::uint64_t i = 0; i <= 5; ++i, now += 1.0) m.progress({SetupStep::write, i, 200, {}});
    CHECK(m.view().left == unknown); // too early
    for (std::uint64_t i = 6; i <= 40; ++i, now += 1.0) m.progress({SetupStep::write, i, 200, {}});
    CHECK(m.view().left == "About 3 minutes left");
    now += 30.0; // it stands still: no promise
    CHECK(m.view().left == unknown);
    for (std::uint64_t i = 41; i <= 190; ++i, now += 1.0) m.progress({SetupStep::write, i, 200, {}});
    CHECK(m.view().left == "Almost done");
}

void the_screen_can_be_read() {
    double now = 0.0;
    SetupModel m(SetupLanguage::english, [&now] { return now; });
    SetupPacer pacer;
    std::vector<std::pair<std::string, double>> pages; // and since when
    float bar = 0.0f;
    const auto look = [&](double until) {
        for (; now < until; now += 1.0 / 60) {
            const SetupView &v = pacer.show(m.view(), now);
            if (pages.empty() || pages.back().first != v.title) pages.emplace_back(v.title, now);
            if (!v.bar) continue;
            CHECK(v.fraction >= bar);
            bar = v.fraction;
        }
    };
    // All the work in a tenth of a second.
    look(0.02);
    m.begin(false);
    for (const SetupStep step : {SetupStep::check_disc, SetupStep::decrypt, SetupStep::extract, SetupStep::analyse, SetupStep::translate, SetupStep::write}) {
        m.progress({step, 1, 1, {}});
        look(now + 0.016);
    }
    CHECK(m.view().left.empty() && !pacer.current());
    m.finished();
    const double done = now;
    while (!pacer.over(now) && now < 10.0) look(now + 0.01);
    CHECK(now - done <= 2.0);
    for (std::size_t i = 1; i < pages.size(); ++i) CHECK(pages[i].second - pages[i - 1].second >= 0.8);
    CHECK(pages.back().first == setup_text(SetupText::ready, SetupLanguage::english));

    // The box about the icon: confirming it changes only the box; "Continue", where the page starts, answers.
    for (const bool ticked : {false, true}) {
        SetupModel icon(SetupLanguage::german);
        int answer = -2;
        std::thread asking([&] { answer = icon.ask({SetupQuestion::Kind::icon, {}, 0, ticked ? 1 : 0}); });
        wait_for([&] { return icon.view().options.size() == 2; });
        using Box = SetupView::Option::Box;
        CHECK(icon.view().selected == 1 && icon.view().options[0].box == (ticked ? Box::ticked : Box::empty) && icon.view().options[1].box == Box::none);
        const std::string before = icon.view().fixed_part();
        icon.press(SetupButton::up), icon.press(SetupButton::confirm), icon.press(SetupButton::down);
        CHECK(icon.view().options[0].box == (ticked ? Box::empty : Box::ticked) && icon.view().fixed_part() != before);
        icon.press(SetupButton::confirm);
        asking.join();
        CHECK(answer == (ticked ? 0 : 1));
    }

    // The end with a line about the tile stays long enough to be read.
    SetupModel tile(SetupLanguage::english);
    SetupPacer reading;
    tile.finished(true);
    CHECK(tile.view().note.find(setup_text(SetupText::ready_tile, SetupLanguage::english)) != std::string::npos);
    static_cast<void>(reading.show(tile.view(), 0.0));
    CHECK(!reading.over(2.5) && reading.over(3.5));

    // Steps of 0.3 s each, then a long one: no title shorter than a second, and the bar without a jump.
    SetupModel slow(SetupLanguage::english, [&now] { return now; });
    SetupPacer second;
    std::string title;
    double since = now;
    bar = 0.0f;
    slow.begin(false);
    for (const SetupStep step : {SetupStep::check_disc, SetupStep::decrypt, SetupStep::extract, SetupStep::analyse, SetupStep::translate, SetupStep::write}) {
        for (std::uint64_t i = 0; i <= 20; ++i) {
            slow.progress({step, i, 20, {}});
            for (int frame = 0; frame < (step == SetupStep::translate ? 20 : 1); ++frame, now += 1.0 / 60) {
                const SetupView &v = second.show(slow.view(), now);
                CHECK(v.fraction - bar < 0.05f);
                bar = v.fraction;
                if (v.title == title) continue;
                CHECK(title.empty() || now - since >= SetupPacer::kPage - 0.001);
                title = v.title;
                since = now;
            }
        }
    }
    CHECK(second.current() && slow.view().left != "");

    // An answer is followed at once.
    SetupModel asked(SetupLanguage::english, [&now] { return now; });
    SetupPacer third;
    std::thread work([&] { asked.ask({SetupQuestion::Kind::usb_copy, {}, 5, 0}); });
    wait_for([&] { return asked.view().options.size() == 2; });
    static_cast<void>(third.show(asked.view(), now));
    CHECK(third.current());
    asked.press(SetupButton::confirm);
    third.pressed();
    work.join();
    CHECK(third.show(asked.view(), now + 0.1).options.empty() && third.current());
}

void questions() {
    SetupModel m(SetupLanguage::english);
    int answer = -2;
    std::thread work([&] { answer = m.ask({SetupQuestion::Kind::disc, {"ULUS10391", "ULES01213"}, 0, 0}); });
    wait_for([&] { return m.view().options.size() == 2; });
    CHECK(m.view().options[1].title == "European version" && m.view().options[1].detail == "ULES01213");
    m.press(SetupButton::up); // round to the last
    CHECK(m.view().selected == 1);
    m.press(SetupButton::confirm);
    work.join();
    CHECK(answer == 1 && !m.stopped());
    work = std::thread([&] { answer = m.ask({SetupQuestion::Kind::textures, {"A", "B"}, 0, 9}); });
    wait_for([&] { return m.view().options.size() == 3; });
    CHECK(m.view().selected == 2);
    m.press(SetupButton::confirm);
    work.join();
    CHECK(answer == 2); // without a pack
    work = std::thread([&] { answer = m.ask({SetupQuestion::Kind::usb_copy, {}, 5, 0}); });
    wait_for([&] { return m.view().options.size() == 2; });
    m.press(SetupButton::cancel);
    work.join();
    CHECK(answer == -1 && m.stopped());
}

void stopping_asks_first() {
    SetupModel m(SetupLanguage::english);
    m.begin(false);
    m.progress({SetupStep::translate, 1, 2, {}});
    m.press(SetupButton::cancel);
    CHECK(m.view().options.size() == 2 && m.view().selected == 0);
    m.press(SetupButton::confirm); // "keep going" is marked first
    CHECK(m.view().bar && !m.stopped());
    m.press(SetupButton::cancel);
    m.progress({SetupStep::translate, 2, 2, {}}); // the work goes on meanwhile and the question stays
    CHECK(m.view().options.size() == 2);
    m.press(SetupButton::down);
    m.press(SetupButton::confirm);
    CHECK(m.stopped());
    SetupModel ended(SetupLanguage::english);
    ended.begin(false);
    ended.progress({SetupStep::write, 1, 2, {}});
    ended.press(SetupButton::cancel);
    ended.finished(); // done before the player answered: nothing left to stop
    CHECK(ended.view().cheering && !ended.stopped());
}

void errors() {
    SetupModel m(SetupLanguage::english);
    bool again = false;
    std::thread work([&] { again = m.failed({SetupErrorCode::disc_incomplete, "x", "y"}); });
    wait_for([&] { return m.view().keys.size() == 2; });
    CHECK(m.view().title == setup_error_text(SetupErrorCode::disc_incomplete, SetupLanguage::english).what);
    m.press(SetupButton::confirm);
    work.join();
    CHECK(again);
    m.no_disc({"/somewhere", true, true, true}); // another PSP game is no error
    CHECK(m.view().icon == SetupView::Icon::disc && m.view().keys.size() == 1);
}

void controller() {
    SetupButtons buttons;
    std::vector<SetupButton> pressed;
    const auto press = [&](SetupButton b) { pressed.push_back(b); };
    buttons.update(pad_bits::kCross, 0.0, press); // held since before the screen
    CHECK(pressed.empty());
    buttons.update(0, 0.1, press);
    buttons.update(pad_bits::kCross, 0.2, press);
    buttons.update(pad_bits::kCross, 0.9, press);
    CHECK(pressed.size() == 1);
    buttons.update(pad_bits::kDown, 1.0, press);
    buttons.update(pad_bits::kDown, 1.3, press);
    CHECK(pressed.size() == 2);
    buttons.update(pad_bits::kDown, 1.5, press); // repeats
    CHECK(pressed.size() == 3 && pressed.back() == SetupButton::down);
    buttons.update(pad_bits::kIntercepted | pad_bits::kCircle, 2.0, press);
    buttons.update(pad_bits::kCircle, 2.1, press);
    CHECK(pressed.size() == 3);
    CHECK(wants_disc_choice(pad_bits::kL1) && !wants_disc_choice(pad_bits::kL1 | pad_bits::kIntercepted) && !wants_disc_choice(0));
}

void a_pack_that_cannot_be_used() {
    SetupModel m(SetupLanguage::german);
    m.pack_trouble(SetupErrorCode::pack_unreadable);
    m.begin(false);
    m.progress({SetupStep::check_disc, 1, 2, {}});
    CHECK(m.view().bar && m.view().note == "Das Texturpaket ist beschädigt oder unvollständig. Kopiere es noch einmal.");
    m.pack_trouble(SetupErrorCode::none);
    CHECK(m.view().note == setup_text(SetupText::once, SetupLanguage::german));
}

void every_page_fits(const char *fonts) {
    for (const SetupLanguage language : kLanguages) {
        SetupRenderer renderer(960, 540, fonts);
        double at = 0.0;
        for (const SetupPage &page : setup_pages()) {
            visit_setup_page(page, language, [&](SetupModel &model) {
                const SetupView view = model.view();
                CHECK(!view.title.empty());
                renderer.draw(view, at += 10.0);
                for (const std::string &text : renderer.overflows()) std::printf("FAIL %s does not fit: %s\n", page.name.c_str(), text.c_str()), ++failures;
                const auto &pixels = renderer.draw(view, at += 10.0);
                CHECK(pixels.size() == 960u * 540u);
                // No bars: the corners and the edges belong to the picture; and nothing is transparent.
                for (const std::size_t corner : {std::size_t{0}, std::size_t{959}}) CHECK((pixels[corner] & 0xFFu) > 40u);
                CHECK(std::all_of(pixels.begin(), pixels.end(), [](std::uint32_t p) { return p >> 24 == 255u; }));
            });
        }
    }
    for (const auto &[w, h] : {std::pair{1280, 800}, {2560, 1080}}) { // other shapes: the background goes on
        SetupRenderer renderer(w, h, fonts);
        SetupModel model(SetupLanguage::german);
        const auto &pixels = renderer.draw(model.view(), 0.0);
        CHECK(pixels.size() == static_cast<std::size_t>(w) * static_cast<std::size_t>(h) && (pixels[0] & 0xFFu) > 40u);
    }
}

void pictures(const char *fonts) {
    // A made-up TMH: one 16x8 picture whose pixel at (x, y) has the colour number y * 16 + x.
    std::vector<std::uint8_t> tmh(16 + 32 + 128 + 16 + 1024);
    const auto put = [&](std::size_t at, std::uint32_t v) {
        for (unsigned i = 0; i < 4; ++i) tmh[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
    };
    std::copy_n(".TMH0.14", 8, tmh.begin());
    put(8, 1), put(16, static_cast<std::uint32_t>(tmh.size() - 16)), put(16 + 24, 5), put(16 + 28, 16u | 8u << 16);
    for (std::size_t i = 0; i < 128; ++i) tmh[48 + i] = static_cast<std::uint8_t>(i);
    put(176 + 8, 3), put(176 + 12, 256);
    for (std::uint32_t i = 0; i < 256; ++i) put(192 + i * 4, 0xFF000000u | i);
    const auto picture = decode_tmh(tmh, 0);
    CHECK(picture && picture->width == 16 && picture->height == 8 && picture->pixels[35] == (0xFF000000u | 35u));
    CHECK(!decode_tmh(tmh, 1));
    for (std::size_t size = 0; size < tmh.size(); size += 7) CHECK(!decode_tmh(std::span(tmh).first(size), 0));
    put(16 + 28, 512u | 512u << 16);
    CHECK(!decode_tmh(tmh, 0)); // larger than what is there
    std::string note;
    CHECK(!load_setup_art("/nowhere.iso", "/nowhere.elf", note) && !note.empty());

    auto art = std::make_shared<SetupArt>();
    art->map = {480, 272, std::vector<std::uint32_t>(480 * 272, 0xFF20C020u)};
    for (auto &p : art->porters) p = {64, 62, std::vector<std::uint32_t>(64 * 62, 0xFFFF0000u)};
    SetupRenderer renderer(960, 540, fonts);
    SetupModel model(SetupLanguage::english);
    renderer.draw(model.view(), 0.0);
    renderer.set_art(art);
    renderer.settle();
    renderer.draw(model.view(), 1.0);
    const auto &pixels = renderer.draw(model.view(), 2.0);
    CHECK((pixels[0] >> 8 & 0xFFu) > 3 * (pixels[0] & 0xFFu));       // the map to the corner
    CHECK((pixels[280 * 960 + 480] & 0xFFFFFFu) == 0xFF0000u);        // a porter in the middle
}

struct FakeDisplay final : SetupDisplay {
    int good, shown = 0;
    bool closed = false;
    explicit FakeDisplay(int pictures) : good(pictures) {}
    bool open(int &w, int &h) override { return w = 320, h = 180, good > 0; }
    bool show(const std::uint32_t *, int, int) override {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return ++shown < good;
    }
    void close() override { closed = true; }
};

void whole_run(const char *fonts) {
    for (const int pictures : {1 << 30, 5, 0}) { // with a display, with one that goes away, and with none
        SetupModel model(SetupLanguage::english);
        SetupArtBox art;
        FakeDisplay display(pictures);
        std::vector<std::string> said;
        std::thread work([&] { run_setup_demo(model, [](double s) { std::this_thread::sleep_for(std::chrono::duration<double>(s / 40.0)); }); });
        std::uint32_t pad = 0;
        SetupWatch watch;
        watch.folder = std::filesystem::temp_directory_path() / "mhf-setup-shots";
        watch.every = 2;
        const bool finished = run_setup_screen(model, art, display, [&] { return pad ^= pad_bits::kCross; }, fonts, [&](const std::string &s) { said.push_back(s); }, &watch);
        work.join();
        CHECK(finished && display.closed && (pictures > 5 ? said.empty() : !said.empty()));
        CHECK(watch.presses > 0 && !watch.pages.empty() && (pictures == 0) == (watch.pictures == 0) && (watch.pictures > 1) == (watch.mean_ms > 0.0));
        int files = 0;
        for (const auto &file : std::filesystem::directory_iterator(watch.folder)) files += file.file_size() > 54 ? 1 : 0;
        CHECK(files == watch.shots && watch.shots == std::min((watch.pictures + 1) / 2, SetupWatch::kShots));
        std::filesystem::remove_all(watch.folder);
    }
    const auto folder = std::filesystem::temp_directory_path() / "mhf-setup-test";
    std::filesystem::create_directories(folder);
    CHECK(remember_disc(folder, "ULES01213"));
    std::string line;
    std::getline(std::ifstream(folder / "disc.txt"), line);
    CHECK(line == "ULES01213" && !remember_disc(folder / "none", "ULES01213"));
    std::filesystem::remove_all(folder);
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) return std::printf("test_setup <fonts folder>\n"), 2;
    texts();
    one_disc_needs_no_button();
    time_left();
    the_screen_can_be_read();
    questions();
    stopping_asks_first();
    errors();
    controller();
    a_pack_that_cannot_be_used();
    every_page_fits(argv[1]);
    pictures(argv[1]);
    whole_run(argv[1]);
    std::printf("%s\n", failures == 0 ? "ok" : "failed");
    return failures == 0 ? 0 : 1;
}
