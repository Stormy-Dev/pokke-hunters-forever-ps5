// SPDX-License-Identifier: GPL-3.0-or-later
#include "setup_model.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace mhf::ps5 {
namespace {

using enum SetupText;
using Icon = SetupView::Icon;
using Layout = SetupView::Layout;
using Style = SetupView::Line::Style;

constexpr const char *kCross = "\xE2\x9C\x95", *kCircle = "\xE2\x97\x8B", *kUpDown = "\xE2\x86\x95";

// How long each step takes next to the others, for one bar over all of them: as measured on a PS5 (9.3 s; the discs of the USA and of Europe alike).
double weight(SetupStep step) {
    switch (step) {
    case SetupStep::check_disc: return 1;
    case SetupStep::decrypt: return 1;
    case SetupStep::extract: return 28;
    case SetupStep::analyse: return 33;
    case SetupStep::translate: return 17;
    case SetupStep::write: return 20;
    case SetupStep::sharpen: return 6000;
    default: return 0;
    }
}

SetupText title_of(SetupStep step) {
    switch (step) {
    case SetupStep::decrypt: return decrypt;
    case SetupStep::extract: return extract;
    case SetupStep::analyse: return analyse;
    case SetupStep::translate: return translate;
    case SetupStep::write: return write;
    case SetupStep::sharpen: return sharpen;
    default: return check_disc;
    }
}

// The errors that are about one of the player's files.
bool about_a_file(SetupErrorCode code) {
    switch (code) {
    case SetupErrorCode::disc_gone:
    case SetupErrorCode::disc_unreadable:
    case SetupErrorCode::disc_incomplete:
    case SetupErrorCode::disc_compressed:
    case SetupErrorCode::disc_archived:
    case SetupErrorCode::disc_changed:
    case SetupErrorCode::other_game:
    case SetupErrorCode::other_version:
    case SetupErrorCode::decrypt_failed:
    case SetupErrorCode::pack_unreadable:
    case SetupErrorCode::pack_archived:
    case SetupErrorCode::pack_unsafe:
    case SetupErrorCode::pack_unsupported: return true;
    default: return false;
    }
}

// A file's name with its middle left out when it is long; whole UTF-8 characters.
std::string shortened(const std::string &name) {
    std::vector<std::size_t> starts;
    for (std::size_t i = 0; i < name.size(); ++i) {
        if ((static_cast<unsigned char>(name[i]) & 0xC0u) != 0x80u) starts.push_back(i);
    }
    constexpr std::size_t kMost = 40, kEnd = 12;
    if (starts.size() <= kMost) return name;
    return name.substr(0, starts[kMost - kEnd - 1]) + "\xE2\x80\xA6" + name.substr(starts[starts.size() - kEnd]);
}

double steady_seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

} // namespace

std::string SetupView::fixed_part() const {
    std::string key = std::to_string(static_cast<int>(layout)) + '|' + std::to_string(static_cast<int>(icon)) + '|' + title + '|' + step + '|' + note + '|' +
                      std::to_string(selected) + (bar ? 'b' : '-') + (waiting ? 'w' : '-') + (cheering ? 'c' : '-');
    for (const Line &l : lines) (key += '|') += std::to_string(static_cast<int>(l.style)) + l.text;
    for (const Option &o : options) (key += '|') += o.title + '/' + o.detail + std::to_string(static_cast<int>(o.box));
    for (const Key &k : keys) (key += '|') += k.shape + k.text;
    return key;
}

void SetupModel::Pace::add(double now, double value) {
    if (seen_.empty()) started_ = now;
    if (!seen_.empty() && value <= seen_.back().second) return;
    if (seen_.size() > 1 && now - seen_.back().first < 0.25) { // many small steps: the newest is enough
        seen_.back().second = value;
        return;
    }
    seen_.emplace_back(now, value);
    while (seen_.size() > 2 && now - seen_[1].first > 30.0) seen_.pop_front();
}

std::optional<double> SetupModel::Pace::seconds_left(double now) const {
    if (seen_.size() < 3 || now - started_ < 8.0) return std::nullopt; // too early to say
    const auto &[from, first] = seen_.front();
    const auto &[to, last] = seen_.back();
    if (last < 0.03 || now - to > 10.0) return std::nullopt; // hardly begun, or it stands still
    // Only a steady pace says anything about the rest: both halves of what was seen must agree.
    const auto &[middle, half] = seen_[seen_.size() / 2];
    const double early = (half - first) / (middle - from), late = (last - half) / (to - middle);
    if (early > 1.6 * late || late > 1.6 * early) return std::nullopt;
    return std::max(0.0, (1.0 - last) * (to - from) / (last - first) - (now - to));
}

SetupModel::SetupModel(SetupLanguage language, Clock clock) : language_(language), clock_(clock ? std::move(clock) : Clock(steady_seconds)) {}

void SetupModel::set(State state) {
    state_ = state;
    const bool stoppable = state == State::working || state == State::copying;
    if (!stoppable) asks_stop_ = false;
}

void SetupModel::searching() {
    const std::lock_guard lock(mutex_);
    set(State::searching);
}

void SetupModel::no_disc(Search search) {
    const std::lock_guard lock(mutex_);
    search_ = std::move(search);
    set(State::no_disc);
}

void SetupModel::receiving(std::uint64_t bytes) {
    const std::lock_guard lock(mutex_);
    bytes_ = bytes;
    set(State::receiving);
}

void SetupModel::begin(bool update, std::vector<SetupStep> steps) {
    const std::lock_guard lock(mutex_);
    update_ = update;
    steps_ = std::move(steps);
    step_ = 0;
    part_ = shown_ = 0.0;
    measured_ = -1;
    work_since_ = clock_();
    set(State::working);
}

void SetupModel::measure(int what, std::uint64_t done, std::uint64_t total) {
    if (measured_ != what) {
        measured_ = what;
        pace_ = {};
    }
    part_ = total == 0 ? 0.0 : std::min(1.0, static_cast<double>(done) / static_cast<double>(total));
    pace_.add(clock_(), part_);
}

void SetupModel::progress(const SetupProgress &p) {
    const std::lock_guard lock(mutex_);
    switch (p.step) {
    case SetupStep::find_disc:
    case SetupStep::find_textures: set(State::searching); return;
    case SetupStep::done: set(State::finished); return;
    case SetupStep::copy_files:
        if (state_ != State::copying) work_since_ = clock_();
        measure(static_cast<int>(p.step), p.done, p.total);
        set(State::copying);
        return;
    default: break;
    }
    const auto at = std::find(steps_.begin(), steps_.end(), p.step);
    if (at == steps_.end()) return; // not one of those begin() named
    step_ = static_cast<std::size_t>(at - steps_.begin());
    measure(static_cast<int>(p.step), p.done, p.total);
    double before = 0.0, all = 0.0;
    for (std::size_t i = 0; i < steps_.size(); ++i) {
        all += weight(steps_[i]);
        if (i < step_) before += weight(steps_[i]);
    }
    if (all > 0.0) shown_ = std::max(shown_, (before + weight(p.step) * part_) / all); // it never goes back
    set(State::working);
}

void SetupModel::pack_trouble(SetupErrorCode code) {
    const std::lock_guard lock(mutex_);
    pack_trouble_ = code;
}

void SetupModel::drive_gone() {
    const std::lock_guard lock(mutex_);
    set(State::drive_gone);
}

int SetupModel::ask(SetupQuestion question) {
    std::unique_lock lock(mutex_);
    question_ = std::move(question);
    answer_.reset();
    set(State::question);
    selected_ = std::clamp(question_.selected, 0, std::max(0, option_count() - 1));
    if (question_.kind == SetupQuestion::Kind::icon || question_.kind == SetupQuestion::Kind::hdr) ticked_ = question_.selected == 1, selected_ = 1; // on "Continue"
    answered_.wait(lock, [this] { return answer_.has_value() || stopped_; });
    set(State::searching);
    return stopped_ ? -1 : *answer_;
}

void SetupModel::trouble(const SetupError &error, const std::string &file) {
    const std::lock_guard lock(mutex_);
    error_ = error;
    file_ = file;
    keeps_looking_ = true;
    set(State::failed);
}

bool SetupModel::failed(const SetupError &error, const std::string &file) {
    std::unique_lock lock(mutex_);
    error_ = error;
    file_ = file;
    keeps_looking_ = false;
    answer_.reset();
    set(State::failed);
    answered_.wait(lock, [this] { return answer_.has_value() || stopped_; });
    set(State::searching);
    return !stopped_;
}

void SetupModel::finished(bool new_tile) {
    const std::lock_guard lock(mutex_);
    new_tile_ = new_tile;
    set(State::finished);
}

bool SetupModel::is_finished() const {
    const std::lock_guard lock(mutex_);
    return state_ == State::finished;
}

int SetupModel::option_count() const {
    switch (question_.kind) {
    case SetupQuestion::Kind::disc: return static_cast<int>(question_.names.size());
    case SetupQuestion::Kind::usb_copy:
    case SetupQuestion::Kind::make:
    case SetupQuestion::Kind::icon:
    case SetupQuestion::Kind::hdr:
    case SetupQuestion::Kind::anew: return 2;
    case SetupQuestion::Kind::textures: return static_cast<int>(question_.names.size() + question_.offers.size()) + 1;
    }
    return 0;
}

bool SetupModel::sharpening() const { return state_ == State::working && !steps_.empty() && steps_[step_] == SetupStep::sharpen; }

bool SetupModel::can_stop() const { return state_ == State::working || state_ == State::copying; }

void SetupModel::press(SetupButton button) {
    const std::lock_guard lock(mutex_);
    const auto close = [this] {
        stopped_ = sharpening_stopped_ = true;
        answered_.notify_all();
    };
    const auto answer = [this](int which) {
        answer_ = which;
        answered_.notify_all();
    };
    if (asks_stop_) {
        const int count = sharpening() ? 3 : 2;
        if (button == SetupButton::up) stop_selected_ = (stop_selected_ + count - 1) % count;
        else if (button == SetupButton::down) stop_selected_ = (stop_selected_ + 1) % count;
        else if (button == SetupButton::confirm && stop_selected_ == count - 1) close();
        else if (button == SetupButton::confirm && count == 3 && stop_selected_ == 0) sharpening_stopped_ = true, asks_stop_ = false;
        else asks_stop_ = false;
        return;
    }
    if (can_stop()) {
        if (button == SetupButton::cancel) {
            asks_stop_ = true;
            stop_selected_ = 0;
        }
        return;
    }
    if (state_ == State::question) {
        const int count = option_count();
        if (answer_ || count == 0) return;
        if (button == SetupButton::up) selected_ = (selected_ + count - 1) % count;
        else if (button == SetupButton::down) selected_ = (selected_ + 1) % count;
        else if (button == SetupButton::confirm && (question_.kind == SetupQuestion::Kind::icon || question_.kind == SetupQuestion::Kind::hdr)) {
            if (selected_ == 0) ticked_ = !ticked_;
            else answer(ticked_ ? 1 : 0);
        } else if (button == SetupButton::confirm) answer(selected_);
        else close();
        return;
    }
    if (state_ == State::finished) return;
    if (button == SetupButton::cancel) close();
    else if (button == SetupButton::confirm && state_ == State::failed && !keeps_looking_) answer(1);
}

std::string SetupModel::time_left(bool whole) const {
    std::optional<double> left = pace_.seconds_left(clock_());
    if (left && whole) {
        // Only what is measured: this step's rest, and nothing said while longer steps are still to come.
        double after = 0.0, all = 0.0;
        for (std::size_t i = 0; i < steps_.size(); ++i) {
            all += weight(steps_[i]);
            if (i > step_) after += weight(steps_[i]);
        }
        if (after > 0.1 * all) left.reset();
    }
    if (!left) return clock_() - work_since_ < 5.0 ? std::string() : std::string(setup_text(a_moment, language_)); // most of it is done by then
    if (*left < 20.0) return std::string(setup_text(soon, language_));
    const int whole_minutes = static_cast<int>(std::ceil(*left / 60.0));
    if (whole_minutes <= 1) return std::string(setup_text(minute_left, language_));
    return setup_text(minutes_left, language_, std::to_string(whole_minutes));
}

void SetupModel::show_question(SetupView &v) const {
    const auto say = [this](SetupText id) { return std::string(setup_text(id, language_)); };
    v.layout = Layout::sheet;
    v.selected = selected_;
    switch (question_.kind) {
    case SetupQuestion::Kind::disc:
        v.icon = Icon::disc;
        v.title = say(choose_disc);
        v.lines = {{Style::body, say(choose_disc_body)}};
        v.note = say(choose_disc_later);
        for (const std::string &disc : question_.names) {
            const bool american = disc.starts_with("ULUS"), european = disc.starts_with("ULES");
            if (american || european) v.options.push_back({say(american ? disc_us : disc_eu), disc});
            else v.options.push_back({disc, ""});
        }
        break;
    case SetupQuestion::Kind::usb_copy:
        v.icon = Icon::usb;
        v.title = say(on_usb);
        v.lines = {{Style::body, setup_text(on_usb_body, language_, setup_size(question_.bytes, language_))}};
        v.options = {{say(usb_copy), say(usb_copy_detail)}, {say(usb_later), say(usb_later_detail)}};
        break;
    case SetupQuestion::Kind::anew:
        v.icon = Icon::question;
        v.title = say(SetupText::anew);
        v.lines = {{Style::body, say(anew_body)}};
        v.options = {{say(anew_yes), say(anew_yes_detail)}, {say(anew_no), say(anew_no_detail)}};
        break;
    case SetupQuestion::Kind::hdr:
        v.icon = Icon::question;
        v.title = say(hdr_title);
        v.lines = {{Style::body, say(hdr_body)}};
        v.options = {{say(hdr_use), say(hdr_use_detail), ticked_ ? SetupView::Option::Box::ticked : SetupView::Option::Box::empty}, {say(icon_go_on), ""}};
        v.note = say(choose_disc_later);
        break;
    case SetupQuestion::Kind::icon:
        v.icon = Icon::disc;
        v.title = say(icon_title);
        v.lines = {{Style::body, say(icon_body)}};
        v.options = {{say(icon_use), say(icon_use_detail), ticked_ ? SetupView::Option::Box::ticked : SetupView::Option::Box::empty}, {say(icon_go_on), ""}};
        v.note = say(choose_disc_later);
        break;
    case SetupQuestion::Kind::make:
        v.icon = Icon::textures;
        v.title = say(question_.sharp ? make_when : make_too);
        v.lines = {{Style::body, say(make_body)}};
        if (question_.sharp) v.options = {{say(make_now), setup_text(make_now_detail, language_, std::to_string(question_.minutes))}};
        else v.options = {{say(make_no), say(make_no_detail)}};
        v.options.push_back({say(make_behind), say(question_.sharp ? make_behind_detail : make_too_detail)});
        break;
    case SetupQuestion::Kind::textures:
        v.icon = Icon::textures;
        if (!question_.offers.empty()) {
            v.title = say(textures_look);
            v.lines = {{Style::body, say(textures_look_body)}};
            for (const std::string &name : question_.names) v.options.push_back({name, say(textures_pack_detail)});
            for (const SharpOffer &o : question_.offers) {
                const bool detailed = o.strength == SharpStrength::detailed;
                const std::string how = o.made ? say(textures_made) : setup_text(textures_takes, language_, std::to_string(o.minutes), setup_size(o.bytes, language_));
                v.options.push_back({say(detailed ? textures_detailed : textures_soft), how + (detailed ? ". BHI RealPLKSR + PBRify V3" : ". PBRify V3")});
            }
            v.options.push_back({say(textures_original), say(textures_none_detail)});
            if (question_.names.empty()) v.lines.push_back({Style::dim, setup_text(textures_own, language_, question_.folder)});
            v.note = say(choose_disc_later);
            break;
        }
        v.title = say(question_.names.size() == 1 ? textures_one : textures_many);
        v.lines = {{Style::body, say(textures_body)}};
        if (question_.names.size() == 1) v.options.push_back({say(textures_use), question_.names[0]});
        else {
            for (const std::string &name : question_.names) v.options.push_back({name, ""});
        }
        v.options.push_back({say(textures_none), say(textures_none_detail)});
        v.note = say(choose_disc_later);
        break;
    }
    v.keys = {{kUpDown, say(key_choose)}, {kCross, say(key_select)}, {kCircle, say(key_close)}};
}

SetupView SetupModel::view() const {
    const std::lock_guard lock(mutex_);
    const auto say = [this](SetupText id) { return std::string(setup_text(id, language_)); };
    SetupView v;
    if (asks_stop_) {
        v.layout = Layout::sheet;
        v.icon = Icon::question;
        v.title = say(stop);
        v.lines = {{Style::body, say(state_ == State::copying ? stop_copy_body : stop_body)}};
        v.options = {{say(stop_no), ""}, {say(stop_yes), ""}};
        if (sharpening()) {
            v.title = say(stop_sharpen);
            v.lines = {{Style::body, say(stop_sharpen_body)}};
            v.options = {{say(stop_play), say(stop_play_detail)}, {say(stop_wait), say(stop_wait_detail)}, {say(stop_close), say(stop_close_detail)}};
        }
        v.selected = stop_selected_;
        v.keys = {{kUpDown, say(key_choose)}, {kCross, say(key_select)}, {kCircle, say(key_back)}};
        return v;
    }
    switch (state_) {
    case State::searching:
        v.icon = Icon::search;
        v.title = say(SetupText::searching);
        v.note = say(searching_hint);
        v.waiting = true;
        v.keys = {{kCircle, say(key_close)}};
        break;
    case State::no_disc:
        v.layout = Layout::sheet;
        v.icon = Icon::disc;
        v.title = say(SetupText::no_disc);
        // Two places at most; after a search that broke off only the one that is sure.
        if (search_.complete) v.lines = {{Style::body, say(no_disc_body)}, {Style::label, say(place_console)}, {Style::path, search_.folder}, {Style::label, say(place_usb)}};
        else v.lines = {{Style::body, say(no_disc_sure)}, {Style::path, search_.folder}};
        if (!search_.drives_visible) v.lines.push_back({Style::dim, say(drives_hidden)});
        else if (search_.other_games) v.lines.push_back({Style::dim, say(other_games)});
        v.lines.push_back({Style::strong, say(goes_on)});
        v.note = say(textures_tip);
        v.waiting = true;
        v.keys = {{kCircle, say(key_close)}};
        break;
    case State::receiving:
        v.layout = Layout::strip;
        v.icon = Icon::disc;
        v.title = say(SetupText::receiving);
        v.left = setup_text(receiving_so_far, language_, setup_size(bytes_, language_));
        v.note = say(receiving_body);
        v.waiting = true;
        v.keys = {{kCircle, say(key_close)}};
        break;
    case State::working:
        v.title = say(steps_.empty() ? check_disc : title_of(steps_[step_]));
        v.step = setup_text(step_of, language_, std::to_string(step_ + 1), std::to_string(std::max<std::size_t>(1, steps_.size())));
        if (update_ && !sharpening()) v.step = say(update) + "  \xC2\xB7  " + v.step;
        if (steps_.size() == 1) v.step.clear();
        v.left = time_left(true);
        v.note = say(sharpening() ? sharpen_note : update_ ? update_note : once);
        if (pack_trouble_ != SetupErrorCode::none) {
            const SetupErrorText text = setup_error_text(pack_trouble_, language_);
            v.note = std::string(text.what) + " " + std::string(text.todo);
            v.left.clear(); // the room is needed
        }
        v.bar = true;
        v.fraction = static_cast<float>(shown_);
        v.keys = {{kCircle, say(sharpening() ? key_play : key_cancel)}};
        break;
    case State::copying:
        v.title = say(SetupText::copying);
        v.left = time_left(false);
        v.note = say(copying_note);
        v.bar = true;
        v.fraction = static_cast<float>(part_);
        v.keys = {{kCircle, say(key_cancel)}};
        break;
    case State::drive_gone:
        v.layout = Layout::sheet;
        v.icon = Icon::usb;
        v.title = say(SetupText::drive_gone);
        v.lines = {{Style::strong, say(drive_gone_body)}, {Style::body, say(drive_gone_rest)}};
        v.waiting = true;
        v.keys = {{kCircle, say(key_close)}};
        break;
    case State::question: show_question(v); break;
    case State::failed: {
        const SetupErrorText own = setup_error_text(error_.code, language_);
        v.layout = Layout::sheet;
        v.icon = Icon::warning;
        v.title = own.what.empty() ? error_.what : std::string(own.what);
        v.lines = {{Style::body, own.todo.empty() ? error_.todo : std::string(own.todo)}};
        if (!file_.empty() && about_a_file(error_.code)) v.lines.push_back({Style::path, shortened(file_)});
        if (keeps_looking_) {
            v.lines.push_back({Style::strong, say(goes_on)});
            v.waiting = true;
            v.keys = {{kCircle, say(key_close)}};
            break;
        }
        v.keys = {{kCross, say(key_again)}, {kCircle, say(key_close)}};
        break;
    }
    case State::finished:
        v.icon = Icon::check;
        v.title = say(ready);
        v.note = say(ready_body);
        if (new_tile_) v.note += " " + say(ready_tile), v.news = true;
        v.cheering = true;
        break;
    }
    return v;
}

} // namespace mhf::ps5
