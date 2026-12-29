// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The setup screen's loop: reads the controller, draws the model's view, shows it. It runs on the thread that calls it
// while the work runs on its own. What is the console's (display, controller) comes in from outside: ps5_setup_screen.cpp.

#include "setup_art.hpp"
#include "setup_flow.hpp"
#include "setup_model.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace mhf::ps5 {

struct SetupDisplay {
    virtual ~SetupDisplay() = default;
    virtual bool open(int &width, int &height) = 0;
    // Shows a picture (RGBA, R in the low byte) and waits as the display does. False: it is gone.
    virtual bool show(const std::uint32_t *pixels, int width, int height) = 0;
    virtual void close() = 0;
};

// The controller's buttons down now, as scePad gives them (host/pad_map.hpp).
using SetupPad = std::function<std::uint32_t()>;

// Which of the four a controller's buttons mean, each only when it goes down; held up and down repeat.
class SetupButtons {
public:
    // Calls `press` for each. `seconds` as for the renderer.
    void update(std::uint32_t buttons, double seconds, const std::function<void(SetupButton)> &press);

private:
    std::uint32_t before_{0xFFFFFFFFu}; // what is held when the screen opens is no press
    double next_{};
};

// What the screen shows of the model, a little behind it where the work is quicker than the eye: a page stays until it can be
// read, steps that are over by then are left out, and the bar runs smoothly. Nothing waits for it until the work is done;
// then what is left of the page, the bar's end and "Ready!" take less than two seconds together.
class SetupPacer {
public:
    static constexpr double kPage = 1.0, kReady = 0.9, kNews = 3.0; // seconds
    [[nodiscard]] const SetupView &show(SetupView now, double seconds);
    // Whether what is shown is where the buttons go: a page that is still to come takes none.
    [[nodiscard]] bool current() const { return current_; }
    void pressed() { answered_ = true; } // after an answer the next page comes at once
    [[nodiscard]] bool over(double seconds) const { return shown_.cheering && seconds - since_ >= (shown_.news ? kNews : kReady); }

private:
    SetupView shown_;
    std::optional<double> done_;
    double since_{}, before_{};
    float bar_{};
    bool any_{}, current_{}, answered_{};
};

// L1 held while the app starts: ask again which disc (SetupText::choose_disc_later says so on the page).
[[nodiscard]] bool wants_disc_choice(std::uint32_t buttons);
// Keeps the chosen disc for the next start in `data`/disc.txt, where SetupFlow (setup_flow.hpp) reads it.
bool remember_disc(const std::filesystem::path &data, const std::string &disc);

// The game's pictures for the screen, handed over by the work's thread once the executable is there.
class SetupArtBox {
public:
    void put(std::shared_ptr<const SetupArt> art) {
        const std::lock_guard lock(mutex_);
        art_ = std::move(art);
    }
    [[nodiscard]] std::shared_ptr<const SetupArt> get() const {
        const std::lock_guard lock(mutex_);
        return art_;
    }

private:
    mutable std::mutex mutex_;
    std::shared_ptr<const SetupArt> art_;
};

// For looking into it from outside (the title's log, MHF_SETUP_SHOTS): nothing of it is needed to run.
struct SetupWatch {
    // Every `every`th picture, made smaller, as folder/setup-0001.bmp and so on, at most kShots; 0: none. They can show the game's
    // pictures and the names of the player's files: for the developer's eyes only. Writing them slows the screen down.
    static constexpr int kShots = 300;
    std::filesystem::path folder;
    int every = 0;
    // What came of it.
    int pictures = 0, presses = 0, shots = 0;
    double first_ms = 0, mean_ms = 0, longest_ms = 0;  // from one picture to the next, after the first
    double draw_mean_ms = 0, draw_longest_ms = 0;      // of these, the drawing
    std::string pages;                                 // each page's title and how long it was shown
};

// Until the model is finished (and that was to be read) or the player closes the app: true for finished. Where
// the display does not open, or goes away, `say` gets each page's title instead, and the work goes on all the same.
bool run_setup_screen(SetupModel &model, const SetupArtBox &art, SetupDisplay &display, const SetupPad &pad, const std::filesystem::path &fonts,
                      const std::function<void(const std::string &)> &say, SetupWatch *watch = nullptr);

// ---- the console's (ps5_setup_screen.cpp)
std::unique_ptr<SetupDisplay> ps5_setup_display();
SetupPad ps5_setup_pad(); // of the user who started the app; closed again when it is destroyed, before the game opens it
SetupLanguage ps5_setup_language();
SetupDrives ps5_setup_drives();

} // namespace mhf::ps5
