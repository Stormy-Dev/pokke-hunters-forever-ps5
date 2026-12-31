// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What the setup screen shows and asks, without drawing it. The work runs in threads of its own and calls the first half of
// SetupModel; the screen's thread calls the second half. All of it may be called from any thread.

#include "setup_text.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace mhf::ps5 {

enum class SetupButton : std::uint8_t { up, down, confirm, cancel };

// The two strengths the disc's own textures are sharpened in: all but the delicate ones through two networks, eight times as large; or
// all through one, four times as large, nearer to the original.
enum class SharpStrength : std::uint8_t { detailed, soft };
struct SharpOffer {
    SharpStrength strength{};
    int minutes{}; // what making it takes, and the room
    std::uint64_t bytes{};
    bool made{};
};

// A question with a list of answers, asked only when there is something to decide.
struct SetupQuestion {
    enum class Kind : std::uint8_t {
        disc,     // `names`: disc numbers ("ULUS10391"); the answer is the place in it
        usb_copy, // the game is played only from the console: `bytes` it needs there; 0 copy, 1 not now
        textures, // `names`: the packs; the answer is the place in it; after them come those of `offers`, and none is the last
        make,     // the sharpened ones are not made yet. 0 `sharp` (they were chosen): now, else not at all; 1 while the game plays
        icon,     // a box to tick, `selected` 1: it is ticked already. The answer: 1 the game's own icon, 0 this app's
        hdr,      // a box to tick, as `icon`: the display takes HDR. 1 on, 0 off
        anew      // the game did not start properly, twice: 0 set it up again, 1 start it all the same
    } kind{};
    std::vector<std::string> names{};
    std::uint64_t bytes{};
    int selected{}; // the answer already marked
    bool sharp{};   // make: they were chosen, and take `minutes`
    int minutes{};
    std::string folder{}; // where a pack of the player's own goes
    std::vector<SharpOffer> offers{}; // textures: the disc's own, sharpened here
};

// What is drawn. All texts are in the player's language.
struct SetupView {
    enum class Layout : std::uint8_t { strip, sheet } layout{Layout::strip}; // work goes on below the picture; or a page to read
    enum class Icon : std::uint8_t { none, search, disc, usb, textures, warning, check, question } icon{Icon::none};
    struct Line {
        enum class Style : std::uint8_t { body, label, path, strong, dim } style{Style::body};
        std::string text;
    };
    struct Option {
        enum class Box : std::uint8_t { none, empty, ticked };
        std::string title, detail;
        Box box{Box::none}; // confirming it changes the box, the page stays
    };
    struct Key {
        std::string shape, text; // the button's sign (UTF-8) and what it does
    };
    std::string title;
    std::string step;  // "Step 3 of 6"
    std::string left;  // the time left, or that it takes a while
    std::string note;  // the small line at the bottom
    std::vector<Line> lines;
    std::vector<Option> options;
    int selected{};
    bool waiting{};    // nothing to do for the player: something moves
    bool bar{};
    float fraction{};  // 0..1
    bool cheering{};   // the end
    bool news{};       // with something to read on it
    std::vector<Key> keys;

    // Everything but what changes while a step goes on.
    [[nodiscard]] std::string fixed_part() const;
};

class SetupModel {
public:
    using Clock = std::function<double()>; // seconds, never going back

    explicit SetupModel(SetupLanguage language, Clock clock = {});

    // ---- for the work ----
    void searching();
    // No disc image yet; the work keeps looking.
    struct Search {
        std::string folder;         // on the console, the exact one: there it is always found
        bool drives_visible{true};  // USB drives come through ShadowMountPlus; without them the player is told to update it
        bool complete{true};        // false: too much to look through
        bool other_games{};         // images of other PSP games were seen: no error, only said
    };
    void no_disc(Search search);
    // A disc image that is still growing.
    void receiving(std::uint64_t bytes);
    // The steps that will run, in order, before the first progress(): "step 2 of 6" counts these.
    void begin(bool update, std::vector<SetupStep> steps = {SetupStep::check_disc, SetupStep::decrypt, SetupStep::extract,
                                                            SetupStep::analyse, SetupStep::translate, SetupStep::write});
    void progress(const SetupProgress &progress); // copy_files, from USB to the console, is a page of its own
    // A texture pack that cannot be used (pack_unreadable, pack_unsupported): said below the bar, and nobody has to press anything.
    void pack_trouble(SetupErrorCode code);
    // Goes away with the next call of any other: the work looks again by itself.
    void drive_gone();
    // Waits for the answer: its place, or -1 when the player closes the app instead.
    int ask(SetupQuestion question);
    // Waits: true to try again, false when the player closes the app. `file`: the name of the player's file it is about.
    bool failed(const SetupError &error, const std::string &file = {});
    // The same page for a file that was found but cannot be used, while the work keeps looking: goes on by itself.
    void trouble(const SetupError &error, const std::string &file = {});
    void finished(bool new_tile = false); // new_tile: the home screen's tile gets the game's original icon
    // The player has closed the app or stopped the work. The work ends soon after it sees this.
    [[nodiscard]] const std::atomic<bool> &stopped() const { return stopped_; }

    // The same for the step that sharpens the textures: also when the player rather plays now.
    [[nodiscard]] const std::atomic<bool> &sharpening_stopped() const { return sharpening_stopped_; }

    // ---- for the screen ----
    void press(SetupButton button);
    [[nodiscard]] SetupView view() const;
    [[nodiscard]] bool is_finished() const;

private:
    enum class State : std::uint8_t { searching, no_disc, receiving, working, copying, drive_gone, question, failed, finished };

    // How fast a bar moves, from what it did in the last half minute.
    class Pace {
    public:
        void add(double now, double value);
        [[nodiscard]] std::optional<double> seconds_left(double now) const;

    private:
        std::deque<std::pair<double, double>> seen_;
        double started_{};
    };

    void set(State state); // with the mutex held
    void measure(int what, std::uint64_t done, std::uint64_t total);
    [[nodiscard]] int option_count() const;
    [[nodiscard]] bool sharpening() const;
    [[nodiscard]] bool can_stop() const; // cancelling loses work, so it asks first
    [[nodiscard]] std::string time_left(bool whole) const;
    void show_question(SetupView &view) const;

    const SetupLanguage language_;
    const Clock clock_;
    std::atomic<bool> stopped_{false}, sharpening_stopped_{false};
    mutable std::mutex mutex_;
    std::condition_variable answered_;
    State state_{State::searching};
    bool new_tile_{};
    bool update_{}, asks_stop_{};
    SetupErrorCode pack_trouble_ = SetupErrorCode::none;
    Search search_;
    std::uint64_t bytes_{};
    std::vector<SetupStep> steps_;
    std::size_t step_{};
    double work_since_{};
    double part_{}, shown_{}; // of the step, of the whole
    int measured_{-1};
    Pace pace_;
    SetupQuestion question_;
    SetupError error_;
    std::string file_;
    bool keeps_looking_{};
    std::optional<int> answer_;
    int selected_{}, stop_selected_{};
    bool ticked_{};
};

} // namespace mhf::ps5
