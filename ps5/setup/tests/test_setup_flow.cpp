// SPDX-License-Identifier: GPL-3.0-or-later
// From files in made-up places to a game that can start (setup_flow.cpp), with a player who presses buttons. The disc
// images are made here: a header and a PARAM.SFO; preparing and checking them is replaced. With MHF_TEST_ISO=<image> the
// whole way also runs on a real disc (only read; nothing of it stays).
#include "zip_builder.hpp"
#include "setup_flow.hpp"
#include "setup_screen.hpp"
#include "start_guard.hpp"
#if defined(MHF_WITH_DIRECT_CODE)
#include "title_code.hpp"
#endif

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

using namespace mhf::ps5;
using namespace mhf::psp::setup;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

static int failures = 0;
#define CHECK(condition) \
    do { \
        if (!(condition)) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition), ++failures; \
    } while (0)

namespace {

using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t kSector = 2048;

void put(Bytes &b, std::size_t at, std::uint32_t v, std::size_t bytes = 4) {
    for (std::size_t i = 0; i < bytes; ++i) b[at + i] = static_cast<std::uint8_t>(v >> (8 * i));
}
std::size_t record(Bytes &b, std::size_t at, std::uint32_t sector, std::uint32_t size, bool folder, const std::string &name) {
    const std::size_t length = (33 + name.size() + 1) & ~std::size_t{1};
    b[at] = static_cast<std::uint8_t>(length);
    put(b, at + 2, sector);
    put(b, at + 10, size);
    b[at + 25] = folder ? 2 : 0;
    b[at + 32] = static_cast<std::uint8_t>(name.size());
    std::memcpy(&b[at + 33], name.data(), name.size());
    return length;
}

// An image with only /PSP_GAME/PARAM.SFO in it.
Bytes disc(const std::string &id, const std::string &version = "1.01") {
    Bytes sfo(20 + 32);
    std::memcpy(sfo.data(), "\0PSF", 4);
    put(sfo, 4, 0x101), put(sfo, 8, 52), put(sfo, 12, 52 + 21), put(sfo, 16, 2);
    put(sfo, 20, 0, 2), put(sfo, 22, 0x0204, 2), put(sfo, 24, 10), put(sfo, 28, 10), put(sfo, 32, 0);
    put(sfo, 36, 8, 2), put(sfo, 38, 0x0204, 2), put(sfo, 40, 5), put(sfo, 44, 5), put(sfo, 48, 10);
    const auto add = [&sfo](const std::string &s) { sfo.insert(sfo.end(), s.c_str(), s.c_str() + s.size() + 1); };
    add("DISC_ID"), add("DISC_VERSION"), add(id), add(version);
    Bytes image(23 * kSector);
    image[16 * kSector] = 1;
    std::memcpy(&image[16 * kSector + 1], "CD001", 5);
    put(image, 16 * kSector + 80, 23);
    record(image, 16 * kSector + 156, 20, kSector, true, std::string(1, '\0'));
    record(image, 20 * kSector, 21, kSector, true, "PSP_GAME");
    record(image, 21 * kSector, 22, static_cast<std::uint32_t>(sfo.size()), false, "PARAM.SFO");
    std::copy(sfo.begin(), sfo.end(), image.begin() + 22 * kSector);
    return image;
}

// Written an hour ago, so that nothing takes it for a copy under way.
void write(const fs::path &file, const Bytes &data) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char *>(data.data()), static_cast<std::streamsize>(data.size()));
    fs::last_write_time(file, fs::file_time_type::clock::now() - 1h);
}
void pack(const fs::path &folder) {
    const std::string ini = "[options]\nversion = 1\nhash = quick\n[hashes]\n000000000000000000000000 = a.png\n";
    write(folder / "textures.ini", {ini.begin(), ini.end()});
    fs::last_write_time(folder, fs::file_time_type::clock::now() - 1h);
}

struct Code final : GameCode {
    int made = 0, asked = 0;
    bool other_overlays = false; // the image's are not those the code was made from
    SetupError error;
    bool own = true;
    std::vector<SetupStep> steps() const override { return {SetupStep::extract, SetupStep::translate}; }
    bool can_be_made_again() const override { return own; }
    void forget(const fs::path &folder) override { fs::remove(folder / "code"); }
    bool ready(const std::string &, const fs::path &folder, const fs::path &) override { return fs::exists(folder / "code"); }
    SetupError make(const fs::path &, const PreparedDisc &d, const fs::path &folder, const Control &control) override {
        ++asked;
        control.tell(SetupStep::extract, 1, 1);
        if (!other_overlays && fs::exists(folder / "code")) return {};
        other_overlays = false;
        ++made;
        control.tell(SetupStep::translate, 1, 1);
        control.tell(SetupStep::done, 1, 1); // not its to say
        CHECK(d.release != nullptr && fs::exists(folder / "executable.elf"));
        if (error) return std::exchange(error, {});
        write(folder / "code", {1});
        return {};
    }
};

struct Sharp final : SharpTextures {
    int made = 0;
    SetupErrorCode error = SetupErrorCode::none;
    bool waits = false; // until it is stopped
    std::string name = "sharpened.zip";
    fs::path file(const fs::path &folder) const override { return folder / name; }
    int minutes() const override { return 7; }
    std::uint64_t bytes() const override { return 1'000'000'000; }
    SetupError make(const fs::path &image, const fs::path &executable, const fs::path &folder, const Control &control, const std::function<float()> &) override {
        ++made;
        CHECK(fs::exists(image) && fs::exists(executable) && fs::exists(folder / "code"));
        control.tell(SetupStep::sharpen, 1, 3);
        while (waits && !control.stopped()) std::this_thread::sleep_for(1ms);
        if (control.stopped()) return write(folder / (name + ".part"), {'P', 'K', 3, 4}), stopped_error();
        if (error != SetupErrorCode::none) return {error, "", ""};
        write(file(folder), {1});
        return {};
    }
};

struct World {
    fs::path root = fs::temp_directory_path() / ("mhf-setup-flow-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path data = root / "data/mhforever", usb = root / "mnt/usb0";
    SetupOptions options;
    Code code;
    std::string said;
    std::vector<std::string> shown; // the pages' titles, in their order
    std::string end; // the last page's note
    int prepared = 0;
    bool visible = true;
    int icon_pages = 0;
    bool tick = false; // on the page about the icon: change the box before going on

    World() {
        fs::create_directories(data);
        options.data = data;
        options.discs = {"ULUS10391", "ULES01213"};
        options.pause = 5ms;
        options.drives = [this] { return SetupDrives{{{root / "data", Medium::internal}, {usb, Medium::usb}}, visible}; };
        options.log = [this](const std::string &line) { said += line + "\n"; };
        options.prepare = [this](const fs::path &file, PreparedDisc &out, const Control &control) -> SetupError {
            ++prepared;
            Search search;
            DiscHit hit;
            control.tell(SetupStep::check_disc, 1, 1);
            if (!search.disc_at(file, hit)) return {SetupErrorCode::disc_gone, "", ""};
            if (file.filename() == "modded.iso") return {SetupErrorCode::disc_changed, "", ""};
            out.release = hit.release;
            out.executable = {1, 2, 3};
            return {};
        };
    }
    ~World() {
        CHECK(said.find(root.string()) == std::string::npos && said.find(".iso") == std::string::npos); // the player's files stay out of the log
        std::error_code ec;
        fs::remove_all(root, ec);
    }

    std::optional<ReadyGame> quick() { return SetupFlow(options, code).quick(); }
    // Runs it with a player who looks at each new page and presses.
    using Player = std::function<void(SetupModel &, const SetupView &)>;
    std::optional<ReadyGame> run(const Player &player = {}, bool choose = false) {
        SetupFlow flow(options, code);
        SetupModel model(SetupLanguage::english);
        SetupArtBox art;
        ReadyGame game;
        std::atomic<bool> ended{false};
        bool good = false;
        shown.clear();
        std::thread work([&] { good = flow.run(model, art, choose, game), ended = true; });
        std::string before;
        for (int i = 0; !ended && i < 20000; ++i) {
            const SetupView view = model.view();
            if (view.title != before) {
                before = view.title;
                shown.push_back(before);
                if (view.title == setup_text(SetupText::icon_title, SetupLanguage::english)) {
                    ++icon_pages;
                    if (tick) model.press(SetupButton::up), model.press(SetupButton::confirm), model.press(SetupButton::down);
                    model.press(SetupButton::confirm);
                    continue;
                }
                if (player) player(model, view);
            }
            std::this_thread::sleep_for(1ms);
        }
        if (!ended) {
            CHECK(!"the setup did not end");
            while (!ended) model.press(SetupButton::cancel), model.press(SetupButton::down), model.press(SetupButton::confirm);
        }
        work.join();
        end = model.view().note;
        CHECK(good == model.is_finished() || model.stopped());
        return good ? std::optional(game) : std::nullopt;
    }
    bool saw(SetupText id) const { return std::find(shown.begin(), shown.end(), setup_text(id, SetupLanguage::english)) != shown.end(); }
    bool saw(SetupErrorCode code_) const { return std::find(shown.begin(), shown.end(), setup_error_text(code_, SetupLanguage::english).what) != shown.end(); }
};

bool is(const SetupView &view, SetupText id) { return view.title == setup_text(id, SetupLanguage::english); }

void one_disc() {
    World w;
    write(w.root / "data/PSP/GAME/my game.iso", disc("ULUS10391"));
    CHECK(!w.quick());
    const auto game = w.run(); // no button at all
    CHECK(game && game->disc == "ULUS10391" && game->image == w.root / "data/PSP/GAME/my game.iso" && game->textures.empty() && w.code.made == 1);
    CHECK(game && game->executable == w.data / "games/ULUS10391/executable.elf" && fs::exists(game->executable));
    CHECK(w.quick() && w.code.made == 1 && w.prepared == 1);
    // The home screen's tile gets the disc's picture at the end, and the last page says so.
    fs::path picture_of;
    w.options.tile = [&](const ReadyGame &g) { return picture_of = g.image, true; };
    w.options.afresh = true;
    CHECK(w.run());
    CHECK(picture_of == w.root / "data/PSP/GAME/my game.iso" && w.end.find(setup_text(SetupText::ready_tile, SetupLanguage::english)) != std::string::npos);
    w.options.afresh = false, w.options.tile = {};
    w.code.made = w.prepared = 1, w.code.asked = 1;
    // The image was touched: checked again, its code kept.
    fs::last_write_time(w.root / "data/PSP/GAME/my game.iso", fs::file_time_type::clock::now() - 2h);
    CHECK(!w.quick());
    CHECK(w.run() && w.code.made == 1 && w.prepared == 2 && w.code.asked == 2);
    // The same with other code overlays in it: ready() cannot know, make() does.
    fs::last_write_time(w.root / "data/PSP/GAME/my game.iso", fs::file_time_type::clock::now() - 30min);
    w.code.other_overlays = true;
    CHECK(!w.quick() && w.run() && w.code.made == 2 && w.quick());
    w.code.made = 1;
    CHECK(w.quick());
    // A new version of the app: only the code again.
    fs::remove(w.data / "games/ULUS10391/code");
    CHECK(!w.quick());
    CHECK(w.run([](SetupModel &, const SetupView &v) { CHECK(!v.bar || v.step.starts_with("Setting up the update")); }) && w.code.made == 2);
    w.options.afresh = true;
    CHECK(!w.quick());
    w.options.afresh = false;
    // Moved elsewhere: found again.
    fs::rename(w.root / "data/PSP/GAME/my game.iso", w.root / "data/moved.iso");
    CHECK(!w.quick());
    const auto moved = w.run();
    CHECK(moved && moved->image == w.root / "data/moved.iso" && w.code.made == 2);
}

// HDR: asked once where the display takes it, again with L1; the answer goes to the game only in the run it was given.
void hdr_or_not() {
    World w;
    write(w.data / "games/x.iso", disc("ULUS10391"));
    int pages = 0;
    bool takes = false, tick = true;
    w.options.hdr = [&] { return takes; };
    const auto answer = [&](SetupModel &m, const SetupView &v) {
        if (!is(v, SetupText::hdr_title)) return;
        ++pages;
        if (tick) m.press(SetupButton::up), m.press(SetupButton::confirm), m.press(SetupButton::down);
        m.press(SetupButton::confirm);
    };
    auto game = w.run(answer);
    CHECK(game && !game->hdr && pages == 0); // the display takes none
    takes = true;
    CHECK(!w.quick()->hdr);
    game = w.run(answer, true);
    CHECK(game && game->hdr == true && pages == 1);
    CHECK(!w.quick()->hdr); // the menu's own from now on
    fs::remove(w.data / "games/ULUS10391/code");
    game = w.run(answer);
    CHECK(game && !game->hdr && pages == 1);
    game = w.run(answer, true); // ticked already: this takes it away
    CHECK(game && game->hdr == false && pages == 2);
    tick = false;
    game = w.run(answer, true);
    CHECK(game && game->hdr == false && pages == 3);
}

// The tile's icon: the app's own unless the player ticks the game's original one, asked once, and again with L1; and only when the
// texture pack has it.
void which_icon() {
    World w;
    write(w.data / "games/x.iso", disc("ULUS10391"));
    pack(w.data / "textures/ULUS10391");
    const auto yes = [](SetupModel &m, const SetupView &v) { if (is(v, SetupText::textures_one)) m.press(SetupButton::confirm); }; // to the pack
    bool has = true;
    fs::path looked_in;
    w.options.pack_has_icon = [&](const fs::path &p, const std::string &d) { return looked_in = p, has && d == "ULUS10391"; };
    std::optional<bool> brought;
    w.options.tile = [&](const ReadyGame &g) { return brought = g.original_icon, g.original_icon; };
    auto game = w.run();
    CHECK(game && !game->original_icon && brought == false && w.icon_pages == 1 && looked_in == w.data / "textures/ULUS10391"); // only "Continue" pressed: our own
    CHECK(w.end.find(setup_text(SetupText::ready_tile, SetupLanguage::english)) == std::string::npos);
    game = w.quick();
    CHECK(game && !game->original_icon);
    w.tick = true;
    game = w.run(yes, true); // L1, with one disc only
    CHECK(game && game->original_icon && brought == true && w.icon_pages == 2 && w.quick()->original_icon);
    CHECK(w.end.find(setup_text(SetupText::ready_tile, SetupLanguage::english)) != std::string::npos);
    w.tick = false;
    CHECK(w.run(yes, true)->original_icon && w.icon_pages == 3); // ticked already
    fs::remove(w.data / "games/ULUS10391/code"); // an update of the app: not asked again, the choice stays
    game = w.run();
    CHECK(game && game->original_icon && w.icon_pages == 3);
    w.tick = true;
    CHECK(!w.run(yes, true)->original_icon && w.icon_pages == 4 && !w.quick()->original_icon);

    // Set up before there was a choice: our own, and no question.
    Remembered old = Remembered::load(w.data / "setup.txt");
    old.values.erase("icon");
    CHECK(old.save(w.data / "setup.txt"));
    CHECK(!w.quick()->original_icon);
    fs::remove(w.data / "games/ULUS10391/code");
    CHECK(!w.run()->original_icon && w.icon_pages == 4);
    has = false; // the pack has none: no page, not even with L1
    CHECK(!w.run(yes, true)->original_icon && w.icon_pages == 4);

    // Without a pack no page at the first setup; with the first pack the player chooses it comes.
    World later;
    write(later.data / "games/x.iso", disc("ULUS10391"));
    later.options.pack_has_icon = [](const fs::path &, const std::string &) { return true; };
    CHECK(!later.run()->original_icon && later.icon_pages == 0);
    CHECK(!later.run(yes, true)->original_icon && later.icon_pages == 0);
    pack(later.usb / "PSP/TEXTURES/Better");
    later.tick = true;
    game = later.run(yes);
    CHECK(game && game->original_icon && !game->textures.empty() && later.icon_pages == 1);
    fs::rename(later.usb, later.root / "away"); // its drive is gone: the wish stays, there is no pack to take it from
    game = later.quick();
    CHECK(game && game->original_icon && game->textures.empty() && game->textures_gone);
}

void nothing_there_yet() {
    World w;
    w.visible = false;
    write(w.root / "data/PSP/other.iso", disc("ULUS99999"));
    write(w.root / "data/ps2.iso", Bytes(40 * kSector, 7)); // not ours to complain about
    bool told = false;
    const auto game = w.run([&](SetupModel &, const SetupView &v) {
        if (!is(v, SetupText::no_disc)) return;
        told = std::any_of(v.lines.begin(), v.lines.end(), [](const auto &l) { return l.text == setup_text(SetupText::drives_hidden, SetupLanguage::english); });
        write(w.data / "games/x.iso", disc("ULES01213"));
    });
    CHECK(game && game->disc == "ULES01213" && told && w.said.find("no drives visible") != std::string::npos);
}

void wrong_files() {
    World w;
    write(w.data / "games/old.iso", disc("ULUS10391", "1.00"));
    const auto game = w.run([&](SetupModel &, const SetupView &v) { // goes on by itself once the right one is there
        if (v.title != setup_error_text(SetupErrorCode::other_version, SetupLanguage::english).what) return;
        CHECK(v.keys.size() == 1 && std::any_of(v.lines.begin(), v.lines.end(), [](const auto &l) { return l.text == "old.iso"; }));
        write(w.data / "games/new.iso", disc("ULUS10391"));
    });
    CHECK(game && w.saw(SetupErrorCode::other_version) && game->image.filename() == "new.iso");

    World modded; // after an error the other image of the same disc has its turn
    write(modded.data / "games/modded.iso", disc("ULUS10391"));
    write(modded.data / "games/plain.iso", disc("ULUS10391"));
    const auto plain = modded.run([](SetupModel &m, const SetupView &v) {
        if (v.icon == SetupView::Icon::warning) m.press(SetupButton::confirm);
    });
    CHECK(plain && modded.saw(SetupErrorCode::disc_changed) && plain->image.filename() == "plain.iso");

    World failing;
    write(failing.data / "games/a.iso", disc("ULUS10391"));
    failing.code.error = {SetupErrorCode::translate_failed, "", ""};
    CHECK(!failing.run([](SetupModel &m, const SetupView &v) {
        if (v.icon == SetupView::Icon::warning) m.press(SetupButton::cancel);
    }));
    CHECK(!failing.quick() && failing.run() && failing.code.made == 2);

    World full; // told without a figure, which the console does not know either
    write(full.data / "games/a.iso", disc("ULUS10391"));
    full.code.error = {SetupErrorCode::no_space, "", ""};
    CHECK(full.run([](SetupModel &m, const SetupView &v) {
        if (v.icon == SetupView::Icon::warning) m.press(SetupButton::confirm);
    }) && full.saw(SetupErrorCode::no_space) && full.code.made == 2);
}

void two_discs() {
    World w;
    write(w.data / "games/ULUS10391/image.iso", disc("ULUS10391")); // where earlier versions of the app had them
    write(w.data / "games/ULES01213/image.iso", disc("ULES01213"));
    const auto second = [](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::choose_disc)) m.press(SetupButton::down), m.press(SetupButton::confirm);
    };
    const auto first = w.run(second);
    CHECK(first && w.saw(SetupText::choose_disc));
    const std::string chosen = first ? first->disc : "", other = chosen == "ULUS10391" ? "ULES01213" : "ULUS10391";
    CHECK(w.quick() && w.quick()->disc == chosen);
    CHECK(w.run() && !w.saw(SetupText::choose_disc));       // not asked twice
    const auto changed = w.run(second, true);                  // L1: the marked one is the last, one further is the other
    CHECK(changed && changed->disc == other && w.saw(SetupText::choose_disc));
    std::ofstream(w.data / "disc.txt") << (chosen == "ULUS10391" ? "us\n" : "eu\n"); // by hand
    CHECK(!w.quick());
    const auto by_hand = w.run();
    CHECK(by_hand && by_hand->disc == chosen && !w.saw(SetupText::choose_disc));
    w.options.asked = other; // for one run
    const auto once = w.run();
    CHECK(once && once->disc == other && named_disc("ules-01213\r", w.options.discs) == "ULES01213" && named_disc("JP", w.options.discs).empty());
    w.options.asked.clear();
    // disc.txt names one that is gone: the other starts, and quickly from then on.
    std::ofstream(w.data / "disc.txt") << other << "\n";
    fs::remove(w.data / "games" / other / "image.iso");
    CHECK(w.run() && w.quick() && w.quick()->disc == chosen);

    World one; // an app for one release
    one.options.discs = {"ULES01213"};
    write(one.data / "games/a.iso", disc("ULUS10391"));
    write(one.data / "games/b.iso", disc("ULES01213"));
    const auto only = one.run();
    CHECK(only && only->disc == "ULES01213" && !one.saw(SetupText::choose_disc));
}

void from_usb() {
    World w;
    write(w.usb / "game.iso", disc("ULUS10391"));
    const auto copy = [](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::on_usb)) m.press(SetupButton::confirm);
    };
    const auto game = w.run(copy);
    CHECK(game && game->image == w.data / "games/ULUS10391/image.iso" && fs::exists(w.usb / "game.iso") && w.saw(SetupText::on_usb));
    fs::remove_all(w.usb);
    CHECK(w.quick()); // the drive is no longer needed

    World later;
    write(later.usb / "game.iso", disc("ULUS10391"));
    int asked = 0;
    CHECK(!later.run([&](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::on_usb)) ++asked, m.press(SetupButton::down), m.press(SetupButton::confirm);
        if (is(v, SetupText::no_disc)) std::this_thread::sleep_for(50ms), m.press(SetupButton::cancel);
    }));
    CHECK(asked == 1 && later.saw(SetupText::no_disc) && !fs::exists(later.data / "games/ULUS10391/image.iso"));

    World internal; // the one on the console goes first, without a question
    write(internal.usb / "game.iso", disc("ULUS10391"));
    write(internal.root / "data/game.iso", disc("ULUS10391"));
    const auto played = internal.run();
    CHECK(played && played->image == internal.root / "data/game.iso" && !internal.saw(SetupText::on_usb));
}

void textures() {
    World w;
    write(w.data / "games/a.iso", disc("ULUS10391"));
    pack(w.data / "textures/ULUS10391"); // in the app's own folder for this disc: meant to be used
    const auto own = w.run();
    CHECK(own && own->textures == w.data / "textures/ULUS10391" && !w.saw(SetupText::textures_one));
    CHECK(w.quick() && w.quick()->textures == w.data / "textures/ULUS10391");
    pack(w.usb / "PSP/TEXTURES/Better"); // another one turns up: asked, once
    CHECK(!w.quick());
    const auto better = w.run([](SetupModel &m, const SetupView &v) {
        if (!is(v, SetupText::textures_many)) return;
        CHECK(v.options.size() == 3);
        for (std::size_t i = 0; i < v.options.size() && m.view().options[static_cast<std::size_t>(m.view().selected)].title != "Better"; ++i) m.press(SetupButton::down);
        m.press(SetupButton::confirm);
    });
    CHECK(better && better->textures == w.usb / "PSP/TEXTURES/Better" && w.quick() && w.quick()->textures == better->textures);
    fs::rename(w.usb, w.root / "away");
    const auto without = w.quick();
    CHECK(without && without->textures.empty() && without->textures_gone);
    fs::rename(w.root / "away", w.usb);
    const auto none = w.run([](SetupModel &m, const SetupView &v) { // L1, and then no pack
        if (is(v, SetupText::textures_many)) m.press(SetupButton::down), m.press(SetupButton::down), m.press(SetupButton::confirm);
    }, true);
    CHECK(none && w.saw(SetupText::textures_many));
    if (none && !none->textures.empty()) CHECK(w.run([](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::textures_many)) { while (m.view().selected != 2) m.press(SetupButton::down); m.press(SetupButton::confirm); }
    }, true)->textures.empty());
    CHECK(w.quick() && w.quick()->textures.empty() && !w.quick()->textures_gone);
}

// The disc's own textures, sharpened: offered once to who has no pack, and the game can always be played.
// Two strengths: each by itself, the one that is chosen is the one that is made.
void two_strengths() {
    World w;
    Sharp detailed, soft;
    detailed.name = "sharpened-4.zip";
    soft.name = "sharpened-2.zip";
    w.options.sharp = {&detailed, &soft};
    write(w.data / "games/a.iso", disc("ULUS10391"));
    const fs::path folder = w.data / "games/ULUS10391";
    auto game = w.run([](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::textures_look)) { CHECK(v.options.size() == 3 && v.selected == 0); m.press(SetupButton::down), m.press(SetupButton::confirm); }
        if (is(v, SetupText::make_when)) m.press(SetupButton::confirm);
    });
    CHECK(game && detailed.made == 0 && soft.made == 1 && game->textures == folder / "sharpened-2.zip" && game->sharp[1].made && !game->sharp[0].made && !game->sharp[0].behind);
    // The other one from the game's menu, at the next start; and while the game plays.
    CHECK(remember_sharp_wish(w.data, "ULUS10391", {}, SharpStrength::detailed, SharpWish::behind));
    game = w.quick();
    CHECK(game && game->sharp[0].behind && game->sharp[0].use && !game->sharp[1].behind && game->textures == folder / "sharpened-2.zip");
    CHECK(remember_sharp_wish(w.data, "ULUS10391", {}, SharpStrength::detailed, SharpWish::none) && w.quick() && w.quick()->textures == folder / "sharpened-2.zip");
    CHECK(remember_sharp_wish(w.data, "ULUS10391", {}, SharpStrength::detailed, SharpWish::before) && !w.quick());
    game = w.run([](SetupModel &, const SetupView &) {});
    CHECK(game && detailed.made == 1 && soft.made == 1 && game->textures == folder / "sharpened-4.zip" && game->sharp[0].made && game->sharp[1].made);

    // From version 1.1.2: what it made is the soft one, and nothing is made or asked.
    World old;
    old.options.sharp = {&detailed, &soft};
    write(old.data / "games/a.iso", disc("ULUS10391"));
    const fs::path there = old.data / "games/ULUS10391";
    game = old.run([](SetupModel &m, const SetupView &v) { if (is(v, SetupText::textures_look) || is(v, SetupText::make_when)) m.press(SetupButton::confirm); });
    CHECK(game && fs::remove(there / "sharpened-4.zip"));
    write(there / "sharpened-2.zip", {1});
    {
        auto kept = mhf::psp::setup::Remembered::load(old.data / "setup.txt");
        kept.values["textures.ULUS10391"] = "sharpened";
        CHECK(kept.save(old.data / "setup.txt"));
    }
    game = old.quick();
    CHECK(game && game->textures == there / "sharpened-2.zip" && game->sharp[1].made && !game->sharp[0].made && !game->sharp[0].behind);
    CHECK(unnamed_strength(there) == SharpStrength::soft && unnamed_strength(old.data) == SharpStrength::detailed);
}

void sharpened_textures() {
    World w;
    Sharp sharp;
    w.options.sharp[0] = &sharp;
    const fs::path made = w.data / "games/ULUS10391/sharpened.zip";
    const auto first = [](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::textures_look)) m.press(SetupButton::confirm);
        if (is(v, SetupText::make_when)) { CHECK(v.options.size() == 2 && v.selected == 0); m.press(SetupButton::confirm); } // now
    };
    write(w.data / "games/a.iso", disc("ULUS10391"));
    sharp.waits = true;
    auto game = w.run([&](SetupModel &m, const SetupView &v) { // "Play now"
        first(m, v);
        if (is(v, SetupText::sharpen)) { CHECK(v.step == "Step 5 of 5" && v.note == setup_text(SetupText::sharpen_note, SetupLanguage::english)); m.press(SetupButton::cancel); }
        if (is(v, SetupText::stop_sharpen)) { CHECK(v.options.size() == 3 && v.selected == 0); m.press(SetupButton::confirm); }
    });
    CHECK(game && game->textures.empty() && !game->textures_gone && game->textures_problem == SetupErrorCode::none && sharp.made == 1 && w.saw(SetupText::textures_look));
    CHECK(game && game->sharp[0].behind && game->sharp[0].use && w.quick() && w.quick()->sharp[0].behind); // the rest is made meanwhile
    CHECK(remember_sharp_wish(w.data, "ULUS10391", {}, SharpStrength::detailed, SharpWish::before) && !w.quick()); // the game's menu: at the next start
    game = w.run([&](SetupModel &m, const SetupView &v) { // closed in the middle: the game stays set up
        if (is(v, SetupText::sharpen)) { CHECK(v.step.empty()); m.press(SetupButton::cancel); }
        if (is(v, SetupText::stop_sharpen)) m.press(SetupButton::up), m.press(SetupButton::confirm);
    });
    CHECK(!game && w.code.made == 1 && sharp.made == 2 && !w.saw(SetupText::textures_look));
    sharp.waits = false;
    sharp.error = SetupErrorCode::no_space;
    game = w.run();
    CHECK(game && game->textures.empty() && game->textures_problem == SetupErrorCode::no_space && !w.quick()); // the next start tries again
    sharp.error = SetupErrorCode::none;
    game = w.run();
    CHECK(game && game->sharp[0].file == made && game->sharp[0].made && game->pack.empty() && game->textures_asked); // only one kind, just made
    CHECK(game && game->textures == made && w.quick() && w.quick()->textures == made && w.code.made == 1 && sharp.made == 4);
    pack(w.data / "textures/Mine"); // a pack of the player's own turns up: asked, and not told to take it
    CHECK(!w.quick());
    game = w.run([&](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::textures_look)) { CHECK(v.options.size() == 3 && v.selected == 1 && v.options[0].title == "Mine"); m.press(SetupButton::up), m.press(SetupButton::confirm); }
    });
    CHECK(game && game->textures == w.data / "textures/Mine" && sharp.made == 4);
    CHECK(game && game->sharp[0].file == made && game->pack == game->textures && game->textures_asked); // the game's menu has both
    auto later = w.quick();
    CHECK(later && later->sharp[0].file == made && later->pack == w.data / "textures/Mine" && !later->textures_asked);
    game = w.run([&](SetupModel &m, const SetupView &v) { // L1: the originals
        if (is(v, SetupText::textures_look)) { CHECK(v.selected == 0); m.press(SetupButton::down), m.press(SetupButton::down), m.press(SetupButton::confirm); }
    }, true);
    CHECK(game && game->textures.empty() && game->sharp[0].made && game->pack == w.data / "textures/Mine" && w.quick()); // the menu has both all the same
    game = w.run([&](SetupModel &m, const SetupView &v) { // and back: nothing is made twice
        if (is(v, SetupText::textures_look)) { CHECK(v.selected == 2); m.press(SetupButton::up), m.press(SetupButton::confirm); }
    }, true);
    CHECK(game && game->textures == made && sharp.made == 4);
    later = w.quick();
    CHECK(later && later->textures == made && later->sharp[0].file == made && later->pack == w.data / "textures/Mine");

    // Everything stays open: the sharpened ones while the game plays, with a pack of the player's own or without.
    for (const int which : {0, 1, 2, 3}) { // sharpened; own pack, the others as well; own pack alone; the originals, the others as well
        World open;
        Sharp idle;
        open.options.sharp[0] = &idle;
        write(open.data / "games/a.iso", disc("ULUS10391"));
        pack(open.data / "textures/Mine");
        const fs::path own_pack = open.data / "textures/Mine";
        int asked = 0;
        game = open.run([&](SetupModel &m, const SetupView &v) {
            if (is(v, SetupText::textures_look)) {
                const int to = which == 0 ? 1 : which == 3 ? 2 : 0;
                CHECK(v.selected == 0); // the player's own
                for (int i = v.selected; i > to; --i) m.press(SetupButton::up);
                for (int i = v.selected; i < to; ++i) m.press(SetupButton::down);
                m.press(SetupButton::confirm);
            }
            if (is(v, which == 0 ? SetupText::make_when : SetupText::make_too)) {
                ++asked;
                CHECK(v.selected == 0);
                if (which != 2) m.press(SetupButton::down);
                m.press(SetupButton::confirm);
            }
        });
        CHECK(asked == 1 && idle.made == 0); // the game did not wait
        CHECK(game && game->textures == (which == 3 ? fs::path{} : own_pack) && game->pack == own_pack);
        CHECK(game && game->sharp[0].behind == (which != 2) && game->sharp[0].use == (which == 0 || which == 2));
        const auto next = open.quick(); // the same at the next start, without a question
        CHECK(next && next->sharp[0].behind == (which != 2) && next->sharp[0].use == (which == 0 || which == 2) && next->textures == game->textures);
    }

    // Cross and nothing else: the pack of the player's own, else the sharpened ones, made before the game.
    for (const bool has_pack : {true, false}) {
        World cross;
        Sharp made_now;
        cross.options.sharp[0] = &made_now;
        write(cross.data / "games/a.iso", disc("ULUS10391"));
        if (has_pack) pack(cross.data / "textures/Mine");
        game = cross.run([](SetupModel &m, const SetupView &v) { if (!v.options.empty()) m.press(SetupButton::confirm); });
        CHECK(game && cross.saw(SetupText::textures_look) && !game->sharp[0].behind && made_now.made == (has_pack ? 0 : 1));
        CHECK(game && game->textures == cross.data / (has_pack ? "textures/Mine" : "games/ULUS10391/sharpened.zip"));
    }

    // What the game's menu decides, for the next start.
    World menu;
    menu.options.sharp[0] = &sharp;
    write(menu.data / "games/a.iso", disc("ULUS10391"));
    const fs::path mine = menu.data / "textures/ULUS10391", there = menu.data / "games/ULUS10391/sharpened.zip";
    pack(mine);
    game = menu.run();
    CHECK(game && game->textures == mine && game->pack == mine && game->sharp[0].file == there && !game->sharp[0].made && !game->sharp[0].behind);
    CHECK(remember_sharp_wish(menu.data, "ULUS10391", mine, SharpStrength::detailed, SharpWish::behind));
    game = menu.quick();
    CHECK(game && game->sharp[0].behind && game->textures == mine);
    CHECK(remember_sharp_wish(menu.data, "ULUS10391", mine, SharpStrength::detailed, SharpWish::before) && !menu.quick());
    game = menu.run(); // made before the game, without a question
    CHECK(game && game->textures == there && game->sharp[0].made && !game->sharp[0].behind && game->pack == mine && game->textures_asked && !menu.saw(SetupText::textures_look));
    game = menu.quick();
    CHECK(game && game->textures == there && !game->textures_asked);
    CHECK(remember_sharp_wish(menu.data, "ULUS10391", mine, SharpStrength::detailed, SharpWish::none) && menu.quick() && menu.quick()->textures == mine);
    sharp.made = 4;

    World old; // set up before there was this: asked once. One in the app's own folder stays without a word
    write(old.data / "games/a.iso", disc("ULUS10391"));
    CHECK(old.run() && old.quick());
    old.options.sharp[0] = &sharp;
    CHECK(!old.quick());
    sharp.error = SetupErrorCode::textures_failed;
    game = old.run(first);
    CHECK(game && game->textures.empty() && game->textures_problem == SetupErrorCode::textures_failed && old.quick()); // given up
    World own;
    own.options.sharp[0] = &sharp;
    write(own.data / "games/a.iso", disc("ULUS10391"));
    pack(own.data / "textures/ULUS10391");
    game = own.run();
    CHECK(game && game->textures == own.data / "textures/ULUS10391" && !own.saw(SetupText::textures_look) && own.quick());
}

void packed_textures() {
    const std::string ini = "[options]\nversion = 1\nhash = quick\n[games]\nULUS10391 = textures.ini\n[hashes]\n000000000000000000000000 = a.png\n";
    const auto zip = [&](std::uint32_t flags) { return mhf::test::zip({{"Pack/textures.ini", ini}, {"Pack/a.png", "picture", 8, flags}}); };
    const auto answer = [](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::textures_one)) m.press(SetupButton::confirm);
    };
    World w;
    write(w.data / "games/a.iso", disc("ULUS10391"));
    write(w.data / "textures/pack.zip", zip(0));
    const auto with = w.run(answer);
    CHECK(with && w.saw(SetupText::textures_one) && with->textures == w.data / "textures/pack.zip" && with->textures_problem == SetupErrorCode::none);
    CHECK(w.quick() && w.quick()->textures == with->textures); // as it is, not asked again
    auto half = zip(0);
    half.resize(half.size() / 2);
    write(w.data / "textures/pack.zip", half); // the chosen one was replaced by a bad copy: the game starts without it
    const auto damaged = w.quick();
    CHECK(damaged && damaged->textures.empty() && !damaged->textures_gone && damaged->textures_problem == SetupErrorCode::pack_unreadable);

    for (const auto &[file, code] : {std::pair{half, SetupErrorCode::pack_unreadable}, std::pair{zip(1), SetupErrorCode::pack_unsupported}}) { // 1: a password
        World other;
        write(other.data / "games/a.iso", disc("ULUS10391"));
        write(other.data / "textures/pack.zip", file);
        std::string note;
        const auto game = other.run([&](SetupModel &, const SetupView &v) { if (v.bar) note = v.note; });
        CHECK(game && !other.saw(SetupText::textures_one) && game->textures.empty() && game->textures_problem == code);
        CHECK(note.empty() || note.starts_with(setup_error_text(code, SetupLanguage::english).what)); // below the bar, when it is seen: here the work takes no time
        pack(other.data / "textures/ULUS10391"); // a folder that works: nothing to complain about
        const auto fine = other.quick();
        CHECK(fine && fine->textures == other.data / "textures/ULUS10391" && fine->textures_problem == SetupErrorCode::none);
    }
}

void a_short_search() {
    World w; // both discs and a pack in the usual folders: nobody waits for the drives
    write(w.data / "games/us.iso", disc("ULUS10391"));
    write(w.data / "games/eu.iso", disc("ULES01213"));
    w.options.asked = "US";
    write(w.usb / "a/b/other.iso", disc("ULUS10391"));
    const auto drives = [&] { return w.said.find("everywhere") != std::string::npos; };
    CHECK(w.run() && w.said.find("usual folders, ") != std::string::npos && w.said.find(", all") != std::string::npos);
    CHECK(drives()); // a pack may still be there
    w.said.clear();
    w.options.afresh = w.options.count_places = true;
    const std::string ini = "[options]\n";
    write(w.data / "textures/ULUS10391/textures.ini", {ini.begin(), ini.end()}); // it does for both: a question only with two
    fs::last_write_time(w.data / "textures/ULUS10391", fs::file_time_type::clock::now() - 60s); // not being copied any more
    CHECK(w.run() && !drives());
    CHECK(w.said.find("setup: place ") != std::string::npos || w.said.find(" deep): ") != std::string::npos);
    w.said.clear(); // the places have this test's folder in them
}

void failed_starts_are_noticed() {
    World w;
    write(w.data / "games/a.iso", disc("ULUS10391"));
    write(w.data / "memstick/PSP/SAVEDATA/save.bin", {42});
    const auto game = w.run();
    CHECK(game && failed_starts(game->folder) == 0);
    if (!game) return;
    start_begins(game->folder);
    CHECK(w.quick()); // once may be anything
    start_is_good(game->folder);
    start_begins(game->folder);
    CHECK(failed_starts(game->folder) == 1);
    start_begins(game->folder);
    CHECK(!w.quick());
    CHECK(w.run([](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::anew)) m.press(SetupButton::confirm);
    }) && w.saw(SetupText::anew) && w.code.made == 2 && w.quick());
    start_begins(game->folder), start_begins(game->folder);
    CHECK(w.run([](SetupModel &m, const SetupView &v) {
        if (is(v, SetupText::anew)) m.press(SetupButton::down), m.press(SetupButton::confirm);
    }) && w.code.made == 2 && w.quick()); // kept, and not asked at every start
    CHECK(fs::file_size(w.data / "memstick/PSP/SAVEDATA/save.bin") == 1 && fs::exists(w.data / "games/a.iso"));
    start_begins(game->folder), start_begins(game->folder);
    w.code.own = false; // code this app cannot make: nothing to offer
    CHECK(w.quick());
}

void a_real_disc(const char *iso) {
    World w;
    w.options.prepare = prepare_disc;
    fs::create_symlink(iso, w.data / "real.iso");
    const auto started = std::chrono::steady_clock::now();
    const auto game = w.run();
    CHECK(game && w.code.made == 1);
    fs::last_write_time(w.data / "games" / (game ? game->disc : "") / "code", fs::file_time_type::clock::now());
    const auto first = std::chrono::steady_clock::now();
    w.options.afresh = true; // now with the check of the overlays
    CHECK(w.run() && w.code.made == 1);
    const auto ms = [](auto d) { return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(d).count()); };
    std::printf("real disc: first %lld ms, checked again %lld ms\n%s", ms(first - started), ms(std::chrono::steady_clock::now() - first), w.said.c_str());
}

#if defined(MHF_WITH_DIRECT_CODE)
// As on the console: the player's disc image, the real translator, and a file of code that is damaged later.
void a_real_disc_translated(const char *iso) {
    World w;
    w.options.prepare = prepare_disc;
    fs::create_symlink(iso, w.data / "real.iso");
    const auto code = game_code();
    const auto set_up = [&](ReadyGame &game) {
        SetupFlow flow(w.options, *code);
        SetupModel model(SetupLanguage::english);
        SetupArtBox art;
        return flow.run(model, art, false, game);
    };
    ReadyGame game;
    CHECK(!SetupFlow(w.options, *code).quick());
    const auto started = std::chrono::steady_clock::now();
    CHECK(set_up(game));
    if (game.folder.empty()) return;
    std::printf("translated in %lld ms\n%s", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()), w.said.c_str());
    const fs::path file = title_code_file(game.folder, game.disc);
    const auto size = fs::exists(file) ? fs::file_size(file) : 0;
    CHECK(size > 1000000 && SetupFlow(w.options, *code).quick());
    if (size == 0) return;
    // Another image with the same code in it: its overlays are read, the file stays.
    const auto written = fs::last_write_time(file);
    fs::rename(w.data / "real.iso", w.data / "moved.iso");
    CHECK(!SetupFlow(w.options, *code).quick() && set_up(game) && game.image.filename() == "moved.iso" && fs::last_write_time(file) == written);
    { // one byte in the middle
        std::fstream f(file, std::ios::binary | std::ios::in | std::ios::out);
        f.seekg(static_cast<std::streamoff>(size / 2));
        const int byte = f.get();
        f.seekp(static_cast<std::streamoff>(size / 2));
        f.put(static_cast<char>(byte ^ 1));
    }
    CHECK(!SetupFlow(w.options, *code).quick());
    CHECK(set_up(game) && SetupFlow(w.options, *code).quick());
    fs::resize_file(file, size / 2);
    CHECK(!SetupFlow(w.options, *code).quick());
    code->forget(game.folder);
    CHECK(!fs::exists(file) && fs::exists(game.executable));
}
#endif

} // namespace

int main() {
    one_disc();
    which_icon();
    hdr_or_not();
    nothing_there_yet();
    wrong_files();
    two_discs();
    from_usb();
    textures();
    sharpened_textures();
    two_strengths();
    packed_textures();
    a_short_search();
    failed_starts_are_noticed();
    if (const char *iso = std::getenv("MHF_TEST_ISO"); iso != nullptr) {
        a_real_disc(iso);
#if defined(MHF_WITH_DIRECT_CODE)
        a_real_disc_translated(iso);
#endif
    }
    std::printf("%s\n", failures == 0 ? "ok" : "failed");
    return failures == 0 ? 0 : 1;
}
