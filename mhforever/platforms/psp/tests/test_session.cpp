// A player's session of the frontend (session.hpp) driven headless through a SessionIO of the test's own: the runtime's
// host hook polls it, shows the software renderer's picture and feeds the sound through it, and the in-game menu opens
// and closes with its input. Two sessions side by side each keep to their own SessionIO, as split screen runs them.
#include "hdr_color.hpp"
#include "kernel.hpp"
#include "session.hpp"
#include "texture_making.hpp"

#include "check.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#endif

namespace hdr = mhf::psp::hdr;
namespace {

using namespace mhf;
using mhf::psp::Runtime;
using mhf::psp::Session;

struct FakeIO final : psp::SessionIO {
    void rumble(float, float, int) override {}
    void light(int) override {}
    std::atomic<bool> running = true;
    host::GamepadState pad;
    std::vector<host::KeyEvent> keys;
    int polls = 0, presents = 0, keymaps = 0;
    std::size_t audio_frames = 0;
    bool mouse_events = false, cursor = false, text_input = true, relative_mouse = false;

    int escape_after = 0; // above 0: Escape comes after that many polls

    bool poll() override {
        ++polls;
        if (escape_after > 0 && --escape_after == 0) keys.push_back({host::KeyEvent::Kind::Escape, {}});
        return running;
    }
    host::GamepadState input() const override { return pad; }
    host::GamepadState controllers() const override { return pad; }
    bool controller_connected() const override { return true; }
    bool has_keyboard() const override { return true; }
    void set_keymap(const host::KeyBindings &) override { ++keymaps; }
    void set_padmap(const host::PadBindings &) override {}
    std::vector<host::KeyEvent> take_key_events() override { return std::exchange(keys, {}); }
    std::vector<host::MouseEvent> take_mouse_events() override { return {}; }
    void set_mouse_events(bool on) override { mouse_events = on; }
    void set_capture(bool, bool) override {}
    std::vector<host::CapturedInput> take_captured() override { return {}; }
    void set_text_input(bool on) override { text_input = on; }
    void show_cursor(bool on) override { cursor = on; }
    void set_relative_mouse(bool on) override { relative_mouse = on; }
    void mouse_motion(double &x, double &y) const override { x = y = 0.0; }
    std::string clipboard_text() const override { return {}; }
    bool set_clipboard_text(const std::string &) override { return false; }
    void toggle_fullscreen() override {}
    host::Host::WindowRect view_rect() const override { return {0, 0, 960, 544, false}; }
    void view_pixel_size(int &width, int &height) const override {
        width = 960;
        height = 544;
    }
    void present(const std::uint32_t *pixels, int width, int height, int stride) override {
        if (pixels != nullptr && width == 480 && height == 272 && stride == 480) ++presents;
    }
    void queue_audio(const std::int16_t *, std::size_t frames) override { audio_frames += frames; }
    std::size_t queued_audio_frames() const override { return 0; }
};

psp::RuntimeOptions options() {
    psp::RuntimeOptions o;
    o.font_directory = MHF_FONT_DIR;
    return o;
}

// The window is open and no GPU renderer draws: the software renderer's picture goes through the SessionIO.
void open_software(Session &session) {
    session.open = true;
    session.gpu = false;
    session.title = "MHForever - test";
    session.pauses = false; // these tests poll by hand, on one thread
}

// One poll of the runtime's host hook, as the scheduler makes them. The hook reads the host every 2 ms at most: this one counts.
void poll(Runtime &rt) {
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    rt.kernel().host_poll();
}

// Polls for a little more than a vblank and the audio's 5 ms, so that both have their turn.
void poll_a_while(Runtime &rt) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(40);
    while (std::chrono::steady_clock::now() < until) {
        poll(rt);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

// A button of the controller held for a moment, as the menu takes it.
void press(Runtime &rt, FakeIO &io, bool host::GamepadState::*button) {
    io.pad.*button = true;
    poll_a_while(rt);
    io.pad.*button = false;
    poll_a_while(rt);
}

// "Screen display" in the Video tab: offered by a game that knows its display, one for all players, and only what may last is kept.
void check_screen_display() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / ("mhf_test_display_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto saved = [&file] {
        std::ifstream in(file);
        std::string kept;
        for (std::string line; std::getline(in, line);) {
            if (line.starts_with("option.screenDisplay=")) kept = line.substr(line.find('=') + 1);
        }
        return kept;
    };
    FakeIO io, io_b;
    Session session(io), other(io_b);
    open_software(session);
    other.live.screen_display = session.live.screen_display; // as the shell makes a split screen's sessions
    session.controls_file = file;
    Runtime rt(options());
    session.attach(rt, {});
    poll_a_while(rt);
    session.gpu_state = 1; // the renderers that can do it
    const auto open_video = [&] { // the menu opens where it was left
        const auto video = [&session] {
            const overlay::ControlsPage *page = session.menu.view().page();
            return page != nullptr && std::any_of(page->rows.begin(), page->rows.end(), [](const auto &r) { return r.label == "HUD scale" || r.label == "Internal resolution"; });
        };
        press(rt, io, &host::GamepadState::guide);
        for (int i = 0; i < 10 && !video(); ++i) press(rt, io, &host::GamepadState::right_shoulder);
        MHF_CHECK(video());
    };
    const auto row = [&session]() -> const overlay::ControlsPage::Row * {
        const overlay::ControlsPage *page = session.menu.view().page();
        if (page == nullptr) return nullptr;
        for (const auto &r : page->rows) {
            if (r.label == "Screen display") return &r;
        }
        return nullptr;
    };
    open_video();
    MHF_CHECK(session.menu_open && row() == nullptr); // not offered
    press(rt, io, &host::GamepadState::guide);
    session.screen_display_offered = true;
    open_video();
    MHF_CHECK(row() != nullptr);
    if (row() == nullptr) return;
    MHF_CHECK(row()->value == 0 && row()->options == (std::vector<std::string>{"All", "No names", "Names only", "Off"}));
    press(rt, io, &host::GamepadState::right); // into the rows
    for (int i = 0; i < 30 && session.menu.view().page_id != row()->id; ++i) press(rt, io, &host::GamepadState::down);
    MHF_CHECK(session.menu.view().page_id == row()->id);
    const std::array<const char *, 4> kept{"all", "no-names", "all", "all"};
    for (const int step : {1, 2, 3, 0}) {
        for (int i = 0; i < 8 && session.menu.view().page_value != step; ++i) {
            press(rt, io, session.menu.view().page_value > step ? &host::GamepadState::left : &host::GamepadState::right);
        }
        press(rt, io, &host::GamepadState::south);
        MHF_CHECK(session.live.screen_display->load() == static_cast<psp::ScreenDisplay>(step));
        MHF_CHECK(other.live.screen_display->load() == static_cast<psp::ScreenDisplay>(step));
        MHF_CHECK(session.menu_open && row() != nullptr && row()->value == step);
        MHF_CHECK(saved() == kept[static_cast<std::size_t>(step)]);
    }
    std::error_code ec;
    fs::remove(file, ec);
}

// What is changed in the menu is written to the controls file at once, and a full disk leaves the file as it was.
void check_settings_saved() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / ("mhf_test_session_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto text = [&file] {
        std::ifstream in(file);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    FakeIO io;
    Session session(io);
    open_software(session);
    session.controls_file = file;
    Runtime rt(options());
    session.attach(rt, {});
    press(rt, io, &host::GamepadState::guide);
    MHF_CHECK(session.menu_open);
    // From tab to tab until left turns the music down (the first row of the audio tab).
    for (int i = 0; i < 8 && session.music_volume == 100; ++i) {
        press(rt, io, &host::GamepadState::right); // from the tabs into the rows; at 100 it changes nothing
        press(rt, io, &host::GamepadState::left);
        if (session.music_volume == 100) press(rt, io, &host::GamepadState::right_shoulder);
    }
    MHF_CHECK(session.music_volume < 100);
    const std::string saved = text();
    MHF_CHECK(saved.find("padmap=") != std::string::npos);
    MHF_CHECK(saved.find("music-volume=" + std::to_string(session.music_volume) + "\n") != std::string::npos);
    MHF_CHECK(saved.find("sfx-volume=" + std::to_string(session.sfx_volume) + "\n") != std::string::npos);
    MHF_CHECK(!fs::exists(file.string() + ".tmp"));
#ifndef _WIN32
    rlimit limit{};
    MHF_CHECK(getrlimit(RLIMIT_FSIZE, &limit) == 0);
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    const rlimit none{0, limit.rlim_max}; // no file can grow: a full disk
    const int volume = session.music_volume;
    MHF_CHECK(setrlimit(RLIMIT_FSIZE, &none) == 0);
    press(rt, io, &host::GamepadState::left);
    MHF_CHECK(setrlimit(RLIMIT_FSIZE, &limit) == 0);
    std::signal(SIGXFSZ, handler);
    MHF_CHECK(session.music_volume < volume); // it was changed, only not saved
    MHF_CHECK(text() == saved);
    MHF_CHECK(!fs::exists(file.string() + ".tmp"));
    press(rt, io, &host::GamepadState::left); // with room again
    MHF_CHECK(text() != saved && text().find("sfx-volume=") != std::string::npos);
#endif
    std::error_code ec;
    fs::remove(file, ec);
}

// Picks option `value` of the open page's row `row` with the controller, as a player does: to the row, along it, Cross.
void pick(Runtime &rt, FakeIO &io, Session &session, std::size_t row, int value) {
    const auto view = [&session]() -> const overlay::MenuView & { return session.menu.view(); };
    if (view().tabs_focused) press(rt, io, &host::GamepadState::right);
    const auto at_row = [&] {
        const auto &rows = view().page()->rows;
        return static_cast<std::size_t>(std::find_if(rows.begin(), rows.end(), [&](const auto &r) { return r.id == view().page_id; }) - rows.begin());
    };
    for (int i = 0; i < 20 && at_row() != row; ++i) press(rt, io, at_row() > row ? &host::GamepadState::up : &host::GamepadState::down);
    for (int i = 0; i < 20 && view().page_value != value; ++i) {
        press(rt, io, view().page_value > value ? &host::GamepadState::left : &host::GamepadState::right);
    }
    MHF_CHECK(at_row() == row && view().page_value == value);
    press(rt, io, &host::GamepadState::south);
}

// The graphics presets (Frontend::offer_graphics_presets): the Video tab's first row sets everything a preset says and nothing
// else, any single change makes it "Custom", and the controls file keeps what brings the same preset back at the next start.
void check_graphics_presets() {
    namespace fs = std::filesystem;
    using Preset = psp::Frontend::GraphicsPreset;
    const fs::path file = fs::temp_directory_path() / ("mhf_test_presets_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto text = [&file] {
        std::ifstream in(file);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto saved = [&text](const std::string &line) { return ("\n" + text()).find("\n" + line + "\n") != std::string::npos; };
    Preset modern, original;
    modern.name = "Modern";
    modern.scale = 8;
    modern.fps = 120;
    modern.widescreen = modern.smaa = modern.fire = modern.texture_pack = modern.shadows = true;
    modern.game_options = {{"distance", 400}};
    original.name = "Original";
    original.scale = 1;
    original.game_options = {{"distance", 100}, {"not offered", 3}}; // an option this game does not have does not count

    FakeIO io;
    Session session(io);
    open_software(session);
    session.controls_file = file;
    // As a new player starts: the modern preset's settings, one by one.
    session.widescreen_offered = session.widescreen_known = session.shadows_offered = session.shadows_known = true;
    session.live.widescreen = session.live.smaa = session.live.shadow = session.live.fire = true;
    session.live.fire_available = session.live.ambient_occlusion_available = true;
    session.live.shadow_quality = 2;
    session.live.texture_pack_folder = "a pack";
    session.live.texture_pack_mipmaps = true;
    session.live.hud_size = 80;
    session.render_scale = 8;
    session.target_fps = 120;
    int distance = 400, helps = 0;
    psp::Frontend::GameOption far;
    far.setting = "distance";
    far.label = "Distance";
    far.slider = true;
    far.value = distance;
    far.min = 100;
    far.max = 400;
    far.changed = [&distance](int v) { distance = v; };
    psp::Frontend::GameOption help;
    help.setting = "help";
    help.label = "Help";
    help.value = 1;
    help.changed = [&helps](int) { ++helps; };
    session.game_options = {far, help};
    session.graphics_presets = {modern, original};
    session.chosen_scale = 8;
    Runtime rt(options());
    session.attach(rt, {});
    press(rt, io, &host::GamepadState::guide);
    press(rt, io, &host::GamepadState::right_shoulder); // Game, then Video
    const auto row = [&session]() -> const overlay::ControlsPage::Row & { return session.menu.view().page()->rows.front(); };
    const auto shown = [&row] { return row().value >= 0 && row().value < static_cast<int>(row().options.size()) ? row().options[static_cast<std::size_t>(row().value)] : std::string(); };
    MHF_CHECK(session.menu.view().page() != nullptr && row().label == "Graphics preset");
    MHF_CHECK(shown() == "Modern" && row().options.size() == 2);
    MHF_CHECK(session.menu.view().page()->rows[1].detail.find("(recommended)") != std::string::npos); // 8x, the first preset's

    pick(rt, io, session, 0, 1);
    MHF_CHECK(shown() == "Original");
    MHF_CHECK(session.live.scale == 1 && session.render_scale == 1 && session.live.fps == 30 && session.target_fps == 30);
    MHF_CHECK(!session.live.widescreen && !session.live.smaa && !session.live.shadow && !session.live.fire && !session.live.texture_pack);
    MHF_CHECK(distance == 100 && session.game_options[0].value == 100);
    MHF_CHECK(helps == 0 && session.game_options[1].value == 1 && session.live.hud_size == 80 && session.music_volume == 100); // not the picture's
    MHF_CHECK(saved("option.scale=1") && saved("option.fps=30") && saved("option.texturePack=false") && saved("option.smaa=false"));
    MHF_CHECK(saved("option.widescreen=false") && saved("option.projectedShadows=false") && saved("option.fire=original") && saved("option.distance=100"));
    MHF_CHECK(saved("option.shadowQuality=2") && saved("option.shadowDarkness=50")); // as they were, for when the shadows are turned on
    MHF_CHECK(text().find("hud-size") == std::string::npos);

    // One setting of the player's own: "Custom", which stays only while it is so and cannot be chosen.
    pick(rt, io, session, 1, 1); // the resolution: 2x
    MHF_CHECK(session.chosen_scale == 2 && saved("option.scale=2"));
    MHF_CHECK(shown() == "Custom" && row().options.size() == 3);
    pick(rt, io, session, 0, 2); // "Custom" itself
    MHF_CHECK(shown() == "Custom" && session.chosen_scale == 2);
    pick(rt, io, session, 1, 0);
    MHF_CHECK(shown() == "Original" && row().options.size() == 2);
    pick(rt, io, session, 2, 1); // the frame rate: 60
    MHF_CHECK(session.target_fps == 60 && saved("option.fps=60") && shown() == "Custom");

    // Split screen: no more is drawn than the player's part of the window shows, and it is the preset all the same.
    session.live.view_scale = 4;
    pick(rt, io, session, 0, 0);
    MHF_CHECK(shown() == "Modern" && session.render_scale == 4 && session.live.scale == 4 && session.live.scale_most == 8);
    MHF_CHECK(session.live.shadow && session.live.shadow_whole_map && session.live.ambient_occlusion && session.live.texture_pack && distance == 400);
    MHF_CHECK(saved("option.scale=8") && saved("option.fps=120") && saved("option.texturePack=true") && saved("option.projectedShadows=true"));

    const auto sizes = [&] { return session.menu.view().page()->rows[1].options.size(); };
    MHF_CHECK(sizes() == 10); // the other players have left: the whole window is this player's again
    session.live.views = 2;
    pick(rt, io, session, 1, 1); // less, for this split screen only
    MHF_CHECK(sizes() == 4 && session.render_scale == 2 && session.chosen_scale == 8 && saved("option.scale=8"));
    pick(rt, io, session, 1, 3);
    session.live.views = 1;

    // What is off or not there does not count; what shows does.
    const auto again = [&] { // the menu closed and opened: made again from the settings
        press(rt, io, &host::GamepadState::guide);
        MHF_CHECK(!session.menu_open);
        press(rt, io, &host::GamepadState::guide);
        MHF_CHECK(session.menu_open);
        for (int i = 0; i < 8 && (session.menu.view().page() == nullptr || row().label != "Graphics preset"); ++i) press(rt, io, &host::GamepadState::right_shoulder);
        return shown();
    };
    session.live.shadow_strength = 1.0f;
    MHF_CHECK(again() == "Custom");
    session.live.shadow_strength = 0.5f;
    session.live.texture_pack = false;
    MHF_CHECK(again() == "Custom");

    // HDR: offered where the display takes it, for the next start; its page only while the window is shown so.
    const auto find = [&](const std::string &label) {
        const auto &rows = session.menu.view().page()->rows;
        return static_cast<std::size_t>(std::find_if(rows.begin(), rows.end(), [&](const auto &r) { return r.label == label; }) - rows.begin());
    };
    const auto has = [&](const std::string &label) { return find(label) < session.menu.view().page()->rows.size(); };
    MHF_CHECK(!has("HDR") && !saved("option.hdr=false"));
    hdr::display.offered = true;
    again();
    MHF_CHECK(has("HDR") && !has("HDR brightness"));
    pick(rt, io, session, find("HDR"), 1);
    MHF_CHECK(hdr::display.wanted && saved("option.hdr=true") && saved("option.hdrPeak=600") && saved("option.hdrWhite=203") && saved("option.hdrEffects=400"));
    hdr::display.active = true;
    again();
    pick(rt, io, session, find("HDR brightness"), 0);
    MHF_CHECK(hdr::display.pattern == hdr::kPeakPattern && session.menu.view().page()->rows.size() == 3 && row().label == "Peak brightness");
    {
        // The page's rows end above the test picture (hdr_out.frag's kPattern), at the window's sizes.
        const overlay::MenuLayout layout = session.menu_layouter->layout(session.menu.view());
        float bottom = 0.0f;
        for (const auto &s : layout.spots) {
            if (s.id >= row().id && s.id <= row().id + 5) bottom = std::max(bottom, s.rect.y + s.rect.h);
        }
        std::printf("the HDR page's rows end at %.1f of 272\n", static_cast<double>(bottom));
        MHF_CHECK(bottom > 0.0f && bottom < 0.56f * 272.0f);
        if (const char *file = std::getenv("MHF_TEST_MENU_PICTURE"); file != nullptr) { // 1280x720, RGBA
            std::vector<std::uint32_t> pixels;
            MHF_CHECK(session.menu_layouter->render(session.menu.view(), 1280, 720, pixels));
            std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char *>(pixels.data()), static_cast<std::streamsize>(pixels.size() * 4u));
        }
    }
    MHF_CHECK(session.menu.view().page_id == row().id); // on the slider: Cross again resets nothing
    press(rt, io, &host::GamepadState::right);
    MHF_CHECK(hdr::display.brightest == 650.0f && saved("option.hdrPeak=650"));
    pick(rt, io, session, 1, 0);
    MHF_CHECK(hdr::display.pattern == hdr::kWhitePattern && row().label == "Picture brightness");
    pick(rt, io, session, 1, 0);
    MHF_CHECK(hdr::display.pattern == hdr::kEffectsPattern && row().label == "Glow of effects");
    pick(rt, io, session, 2, 0); // Reset
    MHF_CHECK(hdr::display.brightest == 600.0f && saved("option.hdrPeak=600"));
    pick(rt, io, session, 1, 0); // Done
    MHF_CHECK(hdr::display.pattern == hdr::kNoPattern && has("HDR brightness"));
    MHF_CHECK(session.menu.view().page_id == session.menu.view().page()->rows[find("HDR brightness")].id);
    pick(rt, io, session, find("HDR brightness"), 0);
    again(); // closing the menu takes the test picture away
    MHF_CHECK(hdr::display.pattern == hdr::kNoPattern && has("HDR brightness"));
    // The first start in HDR: the page opens by itself, once.
    press(rt, io, &host::GamepadState::guide);
    MHF_CHECK(!session.menu_open && saved("option.hdrAdjusted=true"));
    hdr::display.adjusted = false;
    session.hdr_page_due = std::chrono::steady_clock::now();
    poll_a_while(rt);
    MHF_CHECK(session.menu_open && hdr::display.pattern == hdr::kPeakPattern && hdr::display.adjusted);
    MHF_CHECK(row().label == "Peak brightness" && session.menu.view().page_id == row().id && saved("option.hdrAdjusted=true"));
    press(rt, io, &host::GamepadState::guide);
    poll_a_while(rt);
    MHF_CHECK(!session.menu_open && hdr::display.pattern == hdr::kNoPattern);
    press(rt, io, &host::GamepadState::guide);
    hdr::display.offered = hdr::display.active = hdr::display.wanted = false;
    again();

    // Two packs: the switch is a choice, and which one it was is kept while they are off.
    session.live.other_texture_packs = {"another"};
    session.live.texture_pack_names = {"AI detailed", "Texture pack"};
    again();
    // They have a tab of their own.
    const auto on_packs = [&] { return session.menu.view().page() != nullptr && row().label == "HD textures"; };
    for (int i = 0; i < 8 && !on_packs(); ++i) press(rt, io, &host::GamepadState::right_shoulder);
    MHF_CHECK(on_packs());
    const auto rows = session.menu.view().page()->rows;
    const auto packs = static_cast<std::size_t>(std::ranges::find(rows, std::string("HD textures"), &overlay::ControlsPage::Row::label) - rows.begin());
    MHF_CHECK(packs < rows.size() && rows[packs].options.size() == 3 && rows[packs].value == 0);
    pick(rt, io, session, packs, 2);
    MHF_CHECK(session.live.texture_pack && session.live.texture_pack_used == 1 && saved("option.texturePack=true") && saved("option.texturePackUsed=Texture pack"));
    pick(rt, io, session, packs, 0);
    MHF_CHECK(!session.live.texture_pack && session.live.texture_pack_used == 1 && saved("option.texturePack=false") && saved("option.texturePackUsed=Texture pack"));
    pick(rt, io, session, packs, 1);
    MHF_CHECK(session.live.texture_pack && session.live.texture_pack_used == 0 && saved("option.texturePackUsed=AI detailed"));
    session.live.other_texture_packs.clear();

    // The first has still to be made: chosen, the menu asks when; the choice stays as it was until they are there.
    psp::textures::Making making;
    int started = 0, later = 0;
    making.start = [&] { ++started, making.state = psp::textures::Making::State::running; };
    making.at_next_start = [&] { ++later, making.state = psp::textures::Making::State::next_start; };
    making.stop = [&] { making.state = psp::textures::Making::State::not_made; };
    psp::textures::making() = &making;
    session.live.texture_pack = false;
    const auto to_packs = [&] {
        again();
        for (int i = 0; i < 8 && !on_packs(); ++i) press(rt, io, &host::GamepadState::right_shoulder);
        MHF_CHECK(on_packs());
    };
    to_packs();
    MHF_CHECK(row().options.size() == 2 && row().options[1] == "AI detailed (not made yet)");
    const auto asked = [&] { const auto &v = session.menu.view(); return v.tabs.size() == 1 && v.items().size() == 3 && v.items().front().label == "Now, while you play"; };
    pick(rt, io, session, 0, 1);
    MHF_CHECK(session.menu_asking_textures && asked() && !session.live.texture_pack && started == 0);
    press(rt, io, &host::GamepadState::east); // back: nothing happened
    MHF_CHECK(!session.menu_asking_textures && session.menu_open && !asked() && started == 0 && later == 0);
    to_packs();
    pick(rt, io, session, 0, 1);
    MHF_CHECK(asked());
    press(rt, io, &host::GamepadState::south); // the first: now
    MHF_CHECK(started == 1 && later == 0 && !session.live.texture_pack);
    making.percent = 37;
    making.minutes_left = 19;
    poll_a_while(rt);
    MHF_CHECK(on_packs() && std::ranges::any_of(session.menu.view().page()->rows, [](const auto &r) {
        constexpr const char *kHowFar = "AI detailed: 37 % made, about 19 minutes left";
        return r.label == kHowFar || r.detail == kHowFar;
    })); // where it was asked
    making.state = psp::textures::Making::State::done;
    for (int i = 0; i < 4; ++i) press(rt, io, &host::GamepadState::right_shoulder);
    MHF_CHECK(session.live.texture_pack && session.live.texture_pack_used == 0 && saved("option.texturePack=true") && saved("option.texturePackUsed=AI detailed"));
    // Two that are made here, and a pack of the player's own: each is asked for by itself, and only one is made at a time.
    psp::textures::Making soft;
    int soft_started = 0;
    soft.start = [&] { ++soft_started, soft.state = psp::textures::Making::State::running; };
    soft.at_next_start = [&] { soft.state = psp::textures::Making::State::next_start; };
    soft.stop = [&] { soft.state = psp::textures::Making::State::not_made; };
    psp::textures::making(1) = &soft;
    session.live.other_texture_packs = {"soft", "another"};
    session.live.texture_pack_names = {"AI detailed", "AI soft", "Texture pack"};
    to_packs();
    MHF_CHECK(row().options.size() == 4 && row().options[1] == "AI detailed" && row().options[2] == "AI soft (not made yet)" && row().value == 1);
    pick(rt, io, session, 0, 2);
    MHF_CHECK(session.menu_asking_textures == 2 && asked() && session.live.texture_pack_used == 0);
    press(rt, io, &host::GamepadState::south);
    MHF_CHECK(soft_started == 1 && started == 1 && session.live.texture_pack && session.live.texture_pack_used == 0);
    making.state = psp::textures::Making::State::not_made; // as if its file were gone: not while the other is being made
    to_packs();
    pick(rt, io, session, 0, 1);
    MHF_CHECK(!session.menu_asking_textures && started == 1);
    soft.state = psp::textures::Making::State::done;
    poll_a_while(rt);
    MHF_CHECK(session.live.texture_pack && session.live.texture_pack_used == 1 && saved("option.texturePackUsed=AI soft"));
    // What was to be made at the next start gives way to what is asked for after it.
    soft.state = psp::textures::Making::State::next_start;
    to_packs();
    pick(rt, io, session, 0, 1);
    MHF_CHECK(session.menu_asking_textures == 1 && asked());
    press(rt, io, &host::GamepadState::south);
    MHF_CHECK(started == 2 && soft.state == psp::textures::Making::State::not_made);
    psp::textures::making() = psp::textures::making(1) = nullptr;
    session.live.other_texture_packs.clear();
    session.live.texture_pack_used = 0;
    session.live.texture_pack_folder.clear(); // no pack chosen
    MHF_CHECK(again() == "Modern");
    std::error_code ec;
    fs::remove(file, ec);
}

// Without presets (every program that does not ask for them) the menu and the file are as they were.
void check_no_graphics_presets() {
    namespace fs = std::filesystem;
    const fs::path file = fs::temp_directory_path() / ("mhf_test_no_presets_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    FakeIO io;
    Session session(io);
    open_software(session);
    session.controls_file = file;
    Runtime rt(options());
    session.attach(rt, {});
    press(rt, io, &host::GamepadState::guide);
    press(rt, io, &host::GamepadState::right_shoulder);
    const auto &rows = session.menu.view().page()->rows;
    MHF_CHECK(rows.front().label == "Internal resolution" && rows.front().detail.find("(recommended)") != std::string::npos); // 4x
    pick(rt, io, session, 0, 4);
    MHF_CHECK(session.render_scale == 5 && session.live.scale_most == 0 && !fs::exists(file)); // a resolution is not kept
    std::error_code ec;
    fs::remove(file, ec);
}

} // namespace

// The menu pauses the game: the poll after the one that opens it comes back only once it is closed, and the PSP's clock stood still.
void check_menu_pauses() {
    FakeIO io;
    Session session(io);
    open_software(session);
    session.pauses = true;
    Runtime rt(options());
    int extra = 0;
    session.attach(rt, [&extra] { ++extra; });
    poll_a_while(rt);
    const int presents = io.presents, extra_before = extra;
    const std::uint64_t clock = rt.now_us();
    const auto start = std::chrono::steady_clock::now();
    io.pad.guide = true;
    poll(rt);
    MHF_CHECK(session.menu_open);
    io.escape_after = 20; // 16 ms apart with the software picture
    poll(rt);
    const auto real = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
    MHF_CHECK(!session.menu_open);
    MHF_CHECK(io.presents > presents + 5); // the menu went on being shown
    MHF_CHECK(extra <= extra_before + 2);  // the game's own hook did not run
    MHF_CHECK(real > 200000);
    MHF_CHECK(rt.now_us() - clock < static_cast<std::uint64_t>(real) / 2u);
    io.pad.guide = false;
    poll_a_while(rt);
    MHF_CHECK(!session.menu_open);

    // The window closed behind the menu: the pause ends too.
    io.pad.guide = true;
    io.running = true;
    std::thread closer([&io] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        io.running = false;
    });
    poll(rt);
    MHF_CHECK(session.menu_open);
    poll(rt);
    closer.join();
    MHF_CHECK(!io.running);
}

int main() {
    check_menu_pauses();
    check_screen_display();
    check_settings_saved();
    check_graphics_presets();
    check_no_graphics_presets();
    // One session: picture, sound and the menu through its SessionIO only.
    {
        FakeIO io;
        Session session(io);
        open_software(session);
        Runtime rt(options());
        int extra = 0;
        session.attach(rt, [&extra] { ++extra; });
        MHF_CHECK(session.gpu_state == 2); // no GPU renderer: the software renderer draws

        poll_a_while(rt);
        MHF_CHECK(io.polls > 0);
        MHF_CHECK(extra == io.polls);
        MHF_CHECK(io.presents > 0);           // the picture, every vblank
        MHF_CHECK(io.audio_frames >= 1764);   // the cushion of silence, then the mixed sound
        MHF_CHECK(!session.menu_open);
        MHF_CHECK(!io.relative_mouse);

        // The guide button opens the menu: the mouse and the cursor are the menu's now.
        io.pad.guide = true;
        poll(rt);
        MHF_CHECK(session.menu_open);
        MHF_CHECK(io.mouse_events);
        MHF_CHECK(io.cursor);
        MHF_CHECK(!io.text_input);
        io.pad.guide = false;
        poll(rt);
        MHF_CHECK(session.menu_open); // released: the menu stays
        MHF_CHECK(!session.soft_menu.empty()); // drawn for the software picture

        // Escape goes back to the game.
        io.keys.push_back({host::KeyEvent::Kind::Escape, {}});
        poll(rt);
        MHF_CHECK(!session.menu_open);
        MHF_CHECK(!io.mouse_events);
        MHF_CHECK(session.soft_menu.empty());

        // Escape in the game asks for the menu again.
        io.keys.push_back({host::KeyEvent::Kind::Escape, {}});
        poll(rt);
        MHF_CHECK(session.menu_open);
        io.keys.push_back({host::KeyEvent::Kind::Escape, {}});
        poll(rt);
        MHF_CHECK(!session.menu_open);

        // A Controls row waits for a button, and the host reports none (as FakeIO, or a console host without
        // capture): the guide button still cancels it, and the menu goes on.
        io.keys.push_back({host::KeyEvent::Kind::Escape, {}});
        poll(rt);
        MHF_CHECK(session.menu_open);
        session.capture_id = 2000; // the first controller row (session.cpp kPadBase)
        poll_a_while(rt);
        MHF_CHECK(session.capture_id == 2000); // still waiting
        io.pad.guide = true;
        poll_a_while(rt);
        MHF_CHECK(session.capture_id == 0);
        MHF_CHECK(session.menu_open); // the guide that cancelled does not close the menu as well
        io.pad.guide = false;
        poll_a_while(rt);
        MHF_CHECK(session.menu_open);
        io.keys.push_back({host::KeyEvent::Kind::Escape, {}});
        poll_a_while(rt);
        MHF_CHECK(!session.menu_open);

        // The player closed the window: the program is asked to end and nothing else runs in that poll.
        io.running = false;
        const int extra_before = extra, presents_before = io.presents;
        poll(rt);
        MHF_CHECK(extra == extra_before);
        MHF_CHECK(io.presents == presents_before);
    }

    // Two sessions side by side, each with its own SessionIO and runtime: one player's menu is not the other's.
    {
        FakeIO io_a, io_b;
        Session a(io_a), b(io_b);
        open_software(a);
        open_software(b);
        Runtime rt_a(options()), rt_b(options());
        a.attach(rt_a, {});
        b.attach(rt_b, {});
        io_b.pad.guide = true;
        poll(rt_a);
        poll(rt_b);
        MHF_CHECK(!a.menu_open);
        MHF_CHECK(b.menu_open);
        MHF_CHECK(!io_a.mouse_events);
        MHF_CHECK(io_b.mouse_events);
        const int b_polls = io_b.polls, b_presents = io_b.presents;
        poll_a_while(rt_a);
        MHF_CHECK(io_a.presents > 0);
        MHF_CHECK(io_a.audio_frames > 0);
        MHF_CHECK(io_b.polls == b_polls); // a's polls never reach b's SessionIO
        MHF_CHECK(io_b.presents == b_presents);
    }
    return mhf::test::finish("psp_session");
}
