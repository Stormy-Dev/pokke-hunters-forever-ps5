#include "seat_hub.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string>
#include <thread>
#include <utility>

namespace mhf::psp {

namespace {

// A controller for the log: its player's profile or else its name. With a profile the name is a person's (host.hpp), and
// logs get attached to public bug reports.
std::string who(const host::GamepadInfo &pad) {
    if (!pad.profile.empty()) return pad.profile;
    return pad.name.empty() ? "controller " + std::to_string(pad.id) : pad.name;
}

constexpr auto kSignedOutGrace = std::chrono::seconds(3); // a profile missing this long has signed out
constexpr std::size_t kMaxQueuedEvents = 256; // a session that does not take its events loses the oldest

template <typename T>
void append_capped(std::vector<T> &to, std::vector<T> from) {
    for (T &e : from) to.push_back(std::move(e));
    if (to.size() > kMaxQueuedEvents) to.erase(to.begin(), to.end() - static_cast<std::ptrdiff_t>(kMaxQueuedEvents));
}

} // namespace

SeatHub::SeatHub(int players, Layout layout)
    : players_(std::clamp(players, 1, host::kMaxSeats)), layout_(std::move(layout)), seat_map_(players_),
      seats_(static_cast<std::size_t>(players_)), mixer_(players_, kRingFrames) {
    layout_.pictures.resize(static_cast<std::size_t>(players_));
}

SeatHub::~SeatHub() = default;

ViewRect SeatHub::place_in_window(int k, int width, int height) const {
    if (k < 0 || k >= players_) return {};
    const int views = layout_.views > 0 ? layout_.views : players_;
    const int place = layout_.place.empty() ? k
                      : static_cast<std::size_t>(k) < layout_.place.size() ? layout_.place[static_cast<std::size_t>(k)]
                                                                          : -1;
    const std::vector<ViewRect> rects = split_layout(views, width, height, layout_.side_by_side);
    if (place < 0 || place >= static_cast<int>(rects.size())) return {};
    const ViewRect &rect = rects[static_cast<std::size_t>(place)];
    return rects.size() > 1 ? inset(rect, layout_.border) : rect;
}

ViewRect SeatHub::view_in_window(int k, int width, int height) const {
    std::lock_guard lock(mutex_);
    return place_in_window(k, width, height);
}

void SeatHub::set_layout(Layout layout) {
    std::lock_guard lock(mutex_);
    layout_ = std::move(layout);
    layout_.pictures.resize(static_cast<std::size_t>(players_));
}

void SeatHub::leave(int k) {
    if (k < 0 || k >= players_) return;
    leaving_[static_cast<std::size_t>(k)].store(true, std::memory_order_release);
}

SeatHub::Roster SeatHub::roster() const {
    std::lock_guard lock(mutex_);
    Roster r;
    for (const Seat &s : seats_) r.seats.push_back({s.joined, s.pad.name, s.disconnected});
    r.waiting = waiting_;
    r.invited = invited_;
    return r;
}

std::string SeatHub::status(int k) const {
    std::lock_guard lock(mutex_);
    return k >= 0 && k < players_ ? seats_[static_cast<std::size_t>(k)].status : std::string();
}

void SeatHub::quit() {
    {
        std::lock_guard lock(mutex_);
        quit_.store(true, std::memory_order_release);
        jobs_.clear();
    }
    jobs_done_.notify_all();
    joined_.notify_all();
}

std::string SeatHub::prompt(int k) const {
    std::lock_guard lock(mutex_);
    return k >= 0 && k < players_ ? seats_[static_cast<std::size_t>(k)].prompt : std::string();
}

bool SeatHub::wait_for_join(int k, host::GamepadInfo &pad, std::chrono::milliseconds timeout) {
    if (k < 0 || k >= players_) return false;
    std::unique_lock lock(mutex_);
    const Seat &s = seats_[static_cast<std::size_t>(k)];
    joined_.wait_for(lock, timeout, [&] { return s.joined || quitting(); });
    if (!s.joined) return false;
    pad = s.pad;
    return true;
}

int SeatHub::run_games(host::Host &host, Games games) {
    const auto players = static_cast<std::size_t>(players_);
    // Player 1 plays at once, with the controller the program was started with (when the host knows it).
    host::GamepadInfo first;
    if (const std::uint64_t id = host.initial_gamepad(); id != 0) {
        first = host::gamepad_info(host, id);
        seat_map_.assign(0, id, first.profile);
        host.set_seat(0, id);
    }
    {
        std::lock_guard lock(mutex_);
        for (std::size_t k = 0; k < players; ++k) {
            seats_[k].joined = k == 0 || games.at_once;
            if (k == 0) seats_[k].pad = first;
        }
    }
    games_due_ = games.at_once ? players_ : 1;
    if (!games.at_once) {
        const std::string others = players_ == 2 ? "player 2 joins" : "players 2 to " + std::to_string(players_) + " join";
        std::fprintf(stderr, "[split] player 1 plays%s%s; %s with Cross or Options\n", first.id != 0 ? " with " : "",
                     first.id != 0 ? who(first).c_str() : "", others.c_str());
    }
    std::vector<int> results(players, 0);
    std::atomic<std::size_t> left{players};
    std::vector<std::thread> threads;
    threads.reserve(players);
    drop_in_ = games.drop_in;
    for (std::size_t k = 0; k < players; ++k) {
        threads.emplace_back([&, k] {
            const int player = static_cast<int>(k);
            // Drop-in: the seat plays again after its game ended, as often as players join it.
            for (bool again = true; again;) {
                host::GamepadInfo pad;
                std::string shown(1, '\0'); // nothing shown yet
                bool go = true;
                // A seat that joined plays, even when the others are ending (its game then ends at once).
                while (!wait_for_join(player, pad, std::chrono::milliseconds(50))) {
                    if (quitting()) {
                        go = wait_for_join(player, pad, std::chrono::milliseconds(0)); // joined just before
                        break;
                    }
                    if (std::string now = prompt(player); now != shown && games.waiting) {
                        games.waiting(player, now);
                        shown = std::move(now);
                    }
                }
                again = false;
                if (!go) break;
                int code = 1;
                try {
                    if (games.joined) games.joined(player, pad);
                    code = games.start(player, pad);
                } catch (const std::exception &e) {
                    std::fprintf(stderr, "[split] player %d: %s\n", player + 1, e.what());
                }
                results[k] = code;
                if (games.drop_in) {
                    if (player == 0 && !quitting()) {
                        std::fprintf(stderr, "[split] player 1's game has ended: ending every game\n");
                        quit();
                    }
                    try {
                        if (games.left) games.left(player);
                    } catch (const std::exception &e) {
                        std::fprintf(stderr, "[split] player %d: %s\n", player + 1, e.what());
                    }
                    {
                        // Free for the next player: the main thread lets its controller go at its next step.
                        std::lock_guard lock(mutex_);
                        Seat &s = seats_[k];
                        s.joined = false;
                        s.pad = {};
                        s.release = true;
                    }
                    leaving_[k].store(false, std::memory_order_release);
                    if (player != 0) std::fprintf(stderr, "[split] player %d has left\n", player + 1);
                    again = !quitting();
                }
                games_due_.fetch_sub(1);
            }
            left.fetch_sub(1);
        });
    }
    // The host, every ~4 ms, until every game ended. Closing the window ends them all.
    auto quit_since = std::chrono::steady_clock::time_point{};
    bool slow_logged = false;
    for (;;) {
        if (games.poll && !games.poll() && !quitting()) {
            std::fprintf(stderr, "[split] the window was closed: ending every game\n");
            quit();
        }
        step(host);
        if (left.load() == 0) break;
        // Every game that started has ended: the players still waiting have nobody to play with.
        if (!quitting() && games_due_.load() == 0) {
            std::fprintf(stderr, "[split] every game has ended\n");
            quit();
        }
        if (quitting()) {
            const auto now = std::chrono::steady_clock::now();
            if (quit_since == std::chrono::steady_clock::time_point{}) quit_since = now;
            if (!slow_logged && now - quit_since > std::chrono::seconds(10)) {
                slow_logged = true;
                std::fprintf(stderr, "[split] %d game(s) still running 10 s after quitting\n", games_due_.load());
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    quit();
    for (std::thread &t : threads) t.join();
    return results.front();
}

bool SeatHub::on_main_thread(std::function<void(host::Host &)> task) {
    auto job = std::make_shared<Job>();
    job->task = std::move(task);
    std::unique_lock lock(mutex_);
    if (quitting()) return false;
    jobs_.push_back(job);
    jobs_done_.wait(lock, [&] { return job->done || quitting(); });
    return job->done;
}

void SeatHub::step(host::Host &host) {
    // The sessions' calls first: their threads wait for them. quit() is the main thread's too, so a job taken here runs
    // while its caller still waits.
    std::vector<std::shared_ptr<Job>> jobs;
    {
        std::lock_guard lock(mutex_);
        jobs.swap(jobs_);
    }
    if (!jobs.empty()) {
        for (const auto &job : jobs) job->task(host);
        {
            std::lock_guard lock(mutex_);
            for (const auto &job : jobs) job->done = true;
        }
        jobs_done_.notify_all();
    }

    // Drop-in: the seats whose game ended let their controller go (a held Cross does not join again: SeatMap).
    {
        std::lock_guard lock(mutex_);
        for (int k = 0; k < players_; ++k) {
            Seat &s = seats_[static_cast<std::size_t>(k)];
            if (!s.release) continue;
            s.release = false;
            seat_map_.release(k);
        }
    }
    const host::SeatMap::Changes changes = host::sync_seats(host, seat_map_);
    // The controllers that could still join a seat, in the host's order, and the seat each would take (seat_map.hpp) if
    // they all pressed now: a seat shows the name of the first controller that would take it.
    std::array<const host::GamepadInfo *, host::kMaxSeats> takes{};
    std::vector<host::GamepadInfo> free_pads;
    std::vector<std::string> profiles; // every listed controller's (who is still signed in)
    for (int i = 0; i < host.gamepad_count(); ++i) {
        host::GamepadInfo info = host.gamepad(i);
        if (!info.profile.empty()) profiles.push_back(info.profile);
        if (info.id != 0 && info.connected && seat_map_.seat_of(info.id) < 0) free_pads.push_back(std::move(info));
    }
    unsigned promised = 0;
    for (const host::GamepadInfo &pad : free_pads) {
        const int seat = seat_map_.join_seat(pad.profile, promised);
        if (seat < 0) continue;
        promised |= 1u << seat;
        takes[static_cast<std::size_t>(seat)] = &pad;
    }
    {
        std::lock_guard lock(mutex_);
        bool joined = false;
        for (int k = 0; k < players_; ++k) {
            Seat &s = seats_[static_cast<std::size_t>(k)];
            if ((changes.joined & (1u << k)) != 0) {
                if (!s.joined && !quitting()) {
                    s.joined = joined = true;
                    ++games_due_; // counted here, so run_games never sees every game ended while this one is about to start
                    s.pad = host::gamepad_info(host, seat_map_.pad(k));
                } else if (s.joined) {
                    s.pad = host::gamepad_info(host, seat_map_.pad(k)); // its player is back with another controller
                }
            }
            if (s.joined) {
                s.prompt.clear();
                continue;
            }
            const host::GamepadInfo *pad = takes[static_cast<std::size_t>(k)];
            s.prompt = pad != nullptr && !pad->name.empty() ? pad->name + ": press Cross to play" : "Press Cross on a controller to play";
        }
        if (joined) joined_.notify_all();
        for (int k = 0; k < players_; ++k) {
            Seat &s = seats_[static_cast<std::size_t>(k)];
            mixer_.set_playing(k, s.joined);
            s.disconnected = seat_map_.disconnected(k);
        }
        // A player who signed out of the console (a profile the host no longer lists; a controller that is only
        // disconnected stays listed) leaves after a few seconds, as with "Leave split screen": the seat is free again
        // instead of keeping an idle game for someone who is gone. Player 1's game is the program's and stays.
        const auto now = std::chrono::steady_clock::now();
        for (int k = 1; k < players_; ++k) {
            Seat &s = seats_[static_cast<std::size_t>(k)];
            if (!s.joined || s.pad.profile.empty()) {
                s.absent_since = {};
                continue;
            }
            const bool listed = std::find(profiles.begin(), profiles.end(), s.pad.profile) != profiles.end();
            if (listed) {
                s.absent_since = {};
            } else if (s.absent_since == std::chrono::steady_clock::time_point{}) {
                s.absent_since = now;
            } else if (now - s.absent_since >= kSignedOutGrace && !leaving_[static_cast<std::size_t>(k)].load(std::memory_order_acquire)) {
                std::fprintf(stderr, "[split] player %d signed out: leaving\n", k + 1);
                leaving_[static_cast<std::size_t>(k)].store(true, std::memory_order_release);
            }
        }
        waiting_.clear();
        invited_.clear();
        for (const host::GamepadInfo &pad : free_pads) {
            if (seat_map_.join_seat(pad.profile) < 0) continue; // no seat to take
            waiting_.push_back(pad.name);
            // The hint's time runs only while there is a game to show it over.
            if (seats_.front().joined && invites_.invite(pad.id, JoinInvites::any_button(host.gamepad_input(pad.id)), now)) {
                invited_.push_back(pad.name);
            }
        }
    }
    for (int k = 0; k < players_; ++k) {
        const unsigned bit = 1u << k;
        if ((changes.joined & bit) != 0) {
            std::fprintf(stderr, "[split] player %d joined with %s\n", k + 1, who(host::gamepad_info(host, seat_map_.pad(k))).c_str());
        }
        if ((changes.lost & bit) != 0) std::fprintf(stderr, "[split] player %d's controller is gone\n", k + 1);
        if ((changes.back & bit) != 0) std::fprintf(stderr, "[split] player %d's controller is back\n", k + 1);
    }
    const host::Host::WindowRect window = host.window_rect();
    int pixel_w = 0, pixel_h = 0;
    host.window_pixel_size(pixel_w, pixel_h);
    const bool any_pads = host.gamepad_count() > 0;

    {
        std::lock_guard lock(mutex_);
        bool capture = false;
        for (const Seat &s : seats_) capture |= s.capture;
        const bool wheel = seats_.front().capture_wheel;
        if (capture != any_capture_ || wheel != capture_wheel_) {
            host.set_capture(capture, wheel);
            any_capture_ = capture;
            capture_wheel_ = wheel;
        }
        has_actions_ = host.has_action_inputs();
        for (auto &[name, held] : seats_.front().watched) held = host.holds(name);
        const bool action_pressed = step_actions(host);
        for (int k = 0; k < players_; ++k) {
            Seat &s = seats_[static_cast<std::size_t>(k)];
            if (s.padmap) {
                host.set_seat_padmap(k, *s.padmap);
                s.padmap.reset();
            }
            if (s.rumble) {
                // Player 1 without a controller of their own yet: seat 0's would be another's.
                if (seat_map_.pad(k) != 0) host.rumble(k, s.rumble->low, s.rumble->high, s.rumble->ms);
                s.rumble.reset();
            }
            // Told again to a controller that takes the seat over.
            if (const std::uint64_t pad = seat_map_.pad(k); pad != 0 && (s.light != s.light_shown || (pad != s.light_pad && s.light >= 0))) {
                host.light(k, s.light);
                s.light_shown = s.light;
                s.light_pad = pad;
            }
            // An input bound to an action that just went down: the session says first whether it belongs to the action,
            // so the game does not see it as a button for a step.
            if (k != 0 || !action_pressed) s.input = host.seat_input(k);
            s.controller = host.seat_controllers(k);
            s.connected = any_pads && (k == 0 || seat_map_.pad(k) != 0);
            if (capture) {
                std::vector<host::CapturedInput> got = host.take_seat_captured(k);
                if (s.capture) append_capped(s.captured, std::move(got));
            }
            if (pixel_w > 0 && pixel_h > 0) {
                const ViewRect r = place_in_window(k, pixel_w, pixel_h);
                s.view.x = window.x + r.x * window.width / pixel_w;
                s.view.y = window.y + r.y * window.height / pixel_h;
                s.view.width = r.width * window.width / pixel_w;
                s.view.height = r.height * window.height / pixel_h;
            }
            s.view.fullscreen = window.fullscreen;
            const std::string who = "Player " + std::to_string(k + 1);
            if (seat_map_.disconnected(k)) {
                s.status = who + ": the controller is disconnected";
            } else if (!seat_map_.taken(k) && (k > 0 || any_pads)) { // player 1 also plays with the keyboard
                s.status = who + ": press Cross (A) or Options (Start) to join";
            } else {
                s.status.clear();
            }
        }

        // The keyboard and the mouse are player 1's.
        Seat &first = seats_.front();
        if (first.keymap) {
            host.set_keymap(*first.keymap);
            first.keymap.reset();
        }
        if (first.mouse_events != applied_.mouse_events) host.set_mouse_events(applied_.mouse_events = first.mouse_events);
        if (first.text_input != applied_.text_input) host.set_text_input(applied_.text_input = first.text_input);
        if (first.cursor != applied_.cursor) host.show_cursor(applied_.cursor = first.cursor);
        if (first.relative_mouse != applied_.relative_mouse) host.set_relative_mouse(applied_.relative_mouse = first.relative_mouse);
        for (; first.fullscreen_toggles > 0; --first.fullscreen_toggles) host.toggle_fullscreen();
        append_capped(first.keys, host.take_key_events());
        std::vector<host::MouseEvent> mice = host.take_mouse_events();
        if (pixel_w > 0 && pixel_h > 0) {
            // From fractions of the window to fractions of player 1's part of it.
            const ViewRect r = place_in_window(0, pixel_w, pixel_h);
            for (host::MouseEvent &m : mice) {
                m.x = r.width > 0 ? (m.x * static_cast<float>(pixel_w) - static_cast<float>(r.x)) / static_cast<float>(r.width) : m.x;
                m.y = r.height > 0 ? (m.y * static_cast<float>(pixel_h) - static_cast<float>(r.y)) / static_cast<float>(r.height) : m.y;
            }
        }
        if (first.mouse_events) append_capped(first.mice, std::move(mice));
        host.mouse_motion(first.mouse_x, first.mouse_y);
    }

    // The sound: the host's queue kept at kDeviceCushion frames, from every session's ring, never faster than real time
    // (a little more, so that a device whose clock runs fast is still kept fed): a host without a sound device, whose
    // queue stays empty, would otherwise take the sessions' sound as fast as the steps come.
    const auto now = std::chrono::steady_clock::now();
    if (audio_last_ != std::chrono::steady_clock::time_point{}) {
        const double seconds = std::chrono::duration<double>(now - audio_last_).count();
        audio_owed_ = std::min(audio_owed_ + seconds * 44100.0 * 1.02, static_cast<double>(kDeviceCushion));
    }
    audio_last_ = now;
    const std::size_t queued = host.queued_audio_frames();
    std::size_t frames = 0;
    if (queued < kDeviceCushion) {
        frames = std::min({kDeviceCushion - queued, kMaxMixFrames, static_cast<std::size_t>(audio_owed_)});
        audio_owed_ -= static_cast<double>(frames);
    }
    if (frames > 0) {
        mix_buffer_.resize(frames * 2);
        mixer_.mix(mix_buffer_.data(), frames);
        host.queue_audio(mix_buffer_.data(), frames);
    }
    device_queued_.store(queued + frames, std::memory_order_relaxed);
    // MHF_AUDIO_LOG: how loud each player's game was (before the mix's weights), every 5 s: who plays the music.
    static const bool log_levels = std::getenv("MHF_AUDIO_LOG") != nullptr;
    static auto levels_logged = now;
    if (log_levels && now - levels_logged >= std::chrono::seconds(5)) {
        levels_logged = now;
        std::string text;
        const std::vector<double> levels = mixer_.take_levels();
        for (std::size_t i = 0; i < levels.size(); ++i) {
            char part[48];
            std::snprintf(part, sizeof part, " p%zu %.0f%s", i + 1, levels[i], mixer_.weight(static_cast<int>(i)) == 0.0f ? " (muted)" : "");
            text += part;
        }
        std::fprintf(stderr, "[split] sound level (RMS of 32768):%s\n", text.c_str());
    }
}

bool SeatHub::step_actions(host::Host &host) {
    Seat &first = seats_.front();
    if (first.action_names) {
        host.set_action_inputs(*first.action_names);
        first.action_held.assign(first.action_names->size(), 0);
        first.action_down.assign(first.action_names->size(), false);
        first.action_wheel.clear();
        for (const std::string &name : *first.action_names) first.action_wheel.push_back(name == "WheelUp" || name == "WheelDown");
        first.action_names.reset();
        first.action_claims.reset();
    }
    if (first.action_held.empty()) return false;
    if (first.action_claims) {
        host.claim_action_inputs(std::move(*first.action_claims));
        first.action_claims.reset();
    }
    const std::vector<int> held = host.take_action_inputs();
    bool pressed = false;
    for (std::size_t i = 0; i < first.action_held.size() && i < held.size(); ++i) {
        first.action_held[i] = first.action_wheel[i] ? first.action_held[i] + held[i] : held[i];
        pressed |= held[i] != 0 && !first.action_down[i];
        first.action_down[i] = held[i] != 0;
    }
    return pressed;
}

// ---- SeatIO, on the session's thread

host::GamepadState SeatIO::input() const {
    std::lock_guard lock(hub_.mutex_);
    return hub_.seats_[static_cast<std::size_t>(seat_)].input;
}

void SeatIO::set_keymap(const host::KeyBindings &bindings) {
    if (seat_ != 0) return; // the keyboard is player 1's
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_.front().keymap = bindings;
}

void SeatIO::set_padmap(const host::PadBindings &bindings) {
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_[static_cast<std::size_t>(seat_)].padmap = bindings;
}

void SeatIO::rumble(float low, float high, int ms) {
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_[static_cast<std::size_t>(seat_)].rumble = SeatHub::Seat::Rumble{low, high, ms};
}

void SeatIO::light(int rgb) {
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_[static_cast<std::size_t>(seat_)].light = rgb;
}

std::vector<host::KeyEvent> SeatIO::take_key_events() {
    if (seat_ != 0) return {};
    std::lock_guard lock(hub_.mutex_);
    return std::exchange(hub_.seats_.front().keys, {});
}

std::vector<host::MouseEvent> SeatIO::take_mouse_events() {
    if (seat_ != 0) return {};
    std::lock_guard lock(hub_.mutex_);
    return std::exchange(hub_.seats_.front().mice, {});
}

void SeatIO::set_mouse_events(bool on) {
    if (seat_ != 0) return;
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_.front().mouse_events = on;
}

host::GamepadState SeatIO::controllers() const {
    std::lock_guard lock(hub_.mutex_);
    return hub_.seats_[static_cast<std::size_t>(seat_)].controller;
}

bool SeatIO::controller_connected() const {
    std::lock_guard lock(hub_.mutex_);
    return hub_.seats_[static_cast<std::size_t>(seat_)].connected;
}

bool SeatIO::has_action_inputs() const {
    if (seat_ != 0) return false; // the advanced controls are player 1's
    std::lock_guard lock(hub_.mutex_);
    return hub_.has_actions_;
}

// The main thread reads it: an input it has not looked at yet counts as held (it was just pressed).
bool SeatIO::holds(const std::string &input) const {
    if (seat_ != 0) return false;
    std::lock_guard lock(hub_.mutex_);
    return hub_.seats_.front().watched.try_emplace(input, true).first->second;
}

void SeatIO::set_capture(bool on, bool wheel) {
    std::lock_guard lock(hub_.mutex_);
    SeatHub::Seat &s = hub_.seats_[static_cast<std::size_t>(seat_)];
    s.capture = on;
    s.capture_wheel = on && wheel && seat_ == 0;
    if (!on) s.captured.clear();
    s.watched.clear();
}

std::vector<host::CapturedInput> SeatIO::take_captured() {
    std::lock_guard lock(hub_.mutex_);
    return std::exchange(hub_.seats_[static_cast<std::size_t>(seat_)].captured, {});
}

void SeatIO::set_action_inputs(const std::vector<std::string> &names) {
    if (seat_ != 0) return; // the advanced controls are player 1's
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_.front().action_names = names;
}

std::vector<int> SeatIO::take_action_inputs() {
    if (seat_ != 0) return {};
    std::lock_guard lock(hub_.mutex_);
    SeatHub::Seat &s = hub_.seats_.front();
    if (s.action_names) return std::vector<int>(s.action_names->size(), 0); // the main thread has not seen them yet
    std::vector<int> held = s.action_held;
    for (std::size_t i = 0; i < held.size(); ++i) {
        if (s.action_wheel[i]) s.action_held[i] = 0;
    }
    return held;
}

void SeatIO::claim_action_inputs(std::vector<bool> claimed) {
    if (seat_ != 0) return;
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_.front().action_claims = std::move(claimed);
}

void SeatIO::set_text_input(bool on) {
    if (seat_ != 0) return;
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_.front().text_input = on;
}

void SeatIO::show_cursor(bool on) {
    if (seat_ != 0) return;
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_.front().cursor = on;
}

void SeatIO::set_relative_mouse(bool on) {
    if (seat_ != 0) return;
    std::lock_guard lock(hub_.mutex_);
    hub_.seats_.front().relative_mouse = on;
}

void SeatIO::mouse_motion(double &x, double &y) const {
    x = y = 0.0;
    if (seat_ != 0) return;
    std::lock_guard lock(hub_.mutex_);
    x = hub_.seats_.front().mouse_x;
    y = hub_.seats_.front().mouse_y;
}

std::string SeatIO::clipboard_text() const {
    if (seat_ != 0) return {};
    std::string text;
    hub_.on_main_thread([&text](host::Host &host) { text = host.clipboard_text(); });
    return text;
}

bool SeatIO::set_clipboard_text(const std::string &text) {
    if (seat_ != 0) return false;
    bool ok = false;
    hub_.on_main_thread([&](host::Host &host) { ok = host.set_clipboard_text(text); });
    return ok;
}

void SeatIO::toggle_fullscreen() {
    if (seat_ != 0) return;
    std::lock_guard lock(hub_.mutex_);
    ++hub_.seats_.front().fullscreen_toggles;
}

host::Host::WindowRect SeatIO::view_rect() const {
    std::lock_guard lock(hub_.mutex_);
    return hub_.seats_[static_cast<std::size_t>(seat_)].view;
}

void SeatIO::view_pixel_size(int &width, int &height) const {
    std::lock_guard lock(hub_.mutex_);
    const ViewRect &picture = hub_.layout_.pictures[static_cast<std::size_t>(seat_)];
    width = picture.width;
    height = picture.height;
}

void SeatIO::present(const std::uint32_t *, int, int, int) {
    if (present_logged_) return;
    present_logged_ = true;
    std::fprintf(stderr, "[split] player %d: split screen shows only the Vulkan renderer's pictures, not the software "
                         "renderer's\n", seat_ + 1);
}

void SeatIO::queue_audio(const std::int16_t *stereo, std::size_t frames) { hub_.mixer_.input(seat_).push(stereo, frames); }

std::size_t SeatIO::queued_audio_frames() const {
    return hub_.mixer_.input(seat_).queued() + hub_.device_queued_.load(std::memory_order_relaxed);
}

std::string SeatIO::status() const { return hub_.status(seat_); }

} // namespace mhf::psp
