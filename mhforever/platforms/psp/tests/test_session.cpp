// A player's session of the frontend (session.hpp) driven headless through a SessionIO of the test's own: the runtime's
// host hook polls it, shows the software renderer's picture and feeds the sound through it, and the in-game menu opens
// and closes with its input. Two sessions side by side each keep to their own SessionIO, as split screen runs them.
#include "kernel.hpp"
#include "session.hpp"

#include "check.hpp"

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

namespace {

using namespace mhf;
using mhf::psp::Runtime;
using mhf::psp::Session;

struct FakeIO final : psp::SessionIO {
    bool running = true;
    host::GamepadState pad;
    std::vector<host::KeyEvent> keys;
    int polls = 0, presents = 0, keymaps = 0;
    std::size_t audio_frames = 0;
    bool mouse_events = false, cursor = false, text_input = true, relative_mouse = false;

    bool poll() override {
        ++polls;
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

} // namespace

int main() {
    check_settings_saved();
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
