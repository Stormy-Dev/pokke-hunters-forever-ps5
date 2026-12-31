// sceUtility dialogs: message, on-screen keyboard, savedata and network configuration (docs/05-runtime-hle.md §5h).
//
// On the PSP the system draws these dialogs over the game while the game keeps calling *Update every frame. Here
// each dialog is a small state machine: *InitStart reads the request, *Update feeds it the player's input (the
// controller state plus keys/text the frontend forwards), and once the player answers the status moves to FINISHED.
// The frontend draws current_dialog(). With RuntimeOptions::interactive_dialogs off (headless runs, tests) every
// dialog answers at once, like a player who accepts.

#include "hle.hpp"
#include "adhocctl.hpp"
#include "mhf/psp/dialog.hpp"
#include "mhf/psp/host.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <future>
#include <optional>
#include <string>
#include <vector>

namespace mhf::psp::hle {
namespace {

enum DialogStatus : std::uint32_t { kNone = 0, kInit = 1, kRunning = 2, kFinished = 3, kShutdown = 4 };

constexpr std::uint32_t kResultOffset = 0x1C;     // pspUtilityDialogCommon::result
constexpr std::uint32_t kResultCancelled = 1;     // the player backed out
constexpr std::uint32_t kErrorBusy = 0x80110005u; // another dialog of this kind is running

struct Dialog {
    std::uint32_t status{kNone};
    std::uint32_t params{};
};
// The dialogs of one console and what the frontend draws for them.
struct Dialogs {
    Dialog savedata, message, osk, netconf;
    DialogView view;  // what the frontend draws
    DialogView toast; // corner notice, shown on its own until it expires
    std::uint64_t toast_until = 0;
    std::uint64_t version = 0;
};

std::uint32_t get_status(Dialog &d) {
    const std::uint32_t s = d.status;
    if (s == kShutdown) d.status = kNone;
    if (s == kInit) d.status = kRunning;
    return s;
}

// ---------------------------------------------------------------- view and input shared by all dialogs

void publish(Runtime &rt, DialogView view) {
    Dialogs &d = rt.state<Dialogs>();
    view.version = ++d.version;
    d.view = std::move(view);
}
void close_view(Runtime &rt) { publish(rt, {}); }
void show_toast(Runtime &rt, std::string title, std::string message) {
    Dialogs &d = rt.state<Dialogs>();
    d.toast = {};
    d.toast.kind = DialogView::Kind::Toast;
    d.toast.title = std::move(title);
    d.toast.message = std::move(message);
    d.toast.version = ++d.version;
    d.toast_until = rt.now_us() + 2'500'000u;
}

enum class Action { None, Confirm, Cancel, Up, Down, Left, Right, Delete, Space, Done };

// Turns the controller into presses: a button counts when it goes down; held directions repeat.
struct PadReader {
    std::uint32_t previous = ~0u; // everything "held" at open, so the press that opened a dialog is not reused
    std::uint64_t repeat_at = 0;

    void reset(Runtime &rt) { previous = controller_state(rt).buttons; }

    std::vector<Action> read(Runtime &rt) {
        const ControllerState &c = controller_state(rt);
        std::uint32_t now = c.buttons;
        // The left stick works like the d-pad.
        if (c.ly < 48) now |= buttons::kUp;
        if (c.ly > 208) now |= buttons::kDown;
        if (c.lx < 48) now |= buttons::kLeft;
        if (c.lx > 208) now |= buttons::kRight;
        const std::uint32_t pressed = now & ~previous;
        previous = now;
        std::vector<Action> out;
        const auto on = [&](std::uint32_t bit, Action a) {
            if ((pressed & bit) != 0) out.push_back(a);
        };
        on(buttons::kCross, Action::Confirm);
        on(buttons::kCircle, Action::Cancel);
        on(buttons::kSquare, Action::Delete);
        on(buttons::kTriangle, Action::Space);
        on(buttons::kStart, Action::Done);
        constexpr std::uint32_t kDirections = buttons::kUp | buttons::kDown | buttons::kLeft | buttons::kRight;
        const std::uint64_t t = rt.now_us();
        std::uint32_t dirs = pressed & kDirections;
        if (dirs != 0) {
            repeat_at = t + 400'000u;
        } else if ((now & kDirections) != 0 && t >= repeat_at) {
            dirs = now & kDirections;
            repeat_at = t + 90'000u;
        }
        if ((dirs & buttons::kUp) != 0) out.push_back(Action::Up);
        if ((dirs & buttons::kDown) != 0) out.push_back(Action::Down);
        if ((dirs & buttons::kLeft) != 0) out.push_back(Action::Left);
        if ((dirs & buttons::kRight) != 0) out.push_back(Action::Right);
        return out;
    }
};

bool interactive(Runtime &rt) { return rt.options().interactive_dialogs; }

std::string read_utf16(Runtime &rt, std::uint32_t address, std::uint32_t max) {
    std::string out;
    if (address == 0) return out;
    for (std::uint32_t i = 0; i < max; ++i) {
        const std::uint32_t c = rt.memory().load16(address + i * 2u);
        if (c == 0) break;
        // UTF-16 → UTF-8 (BMP only; surrogates are shown as '?').
        if (c < 0x80) {
            out.push_back(static_cast<char>(c));
        } else if (c < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (c >> 6)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        } else if (c >= 0xD800 && c < 0xE000) {
            out.push_back('?');
        } else {
            out.push_back(static_cast<char>(0xE0 | (c >> 12)));
            out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

// ---------------------------------------------------------------- message dialog

constexpr std::uint32_t kMsgMode = 0x34;    // 0 = error code, 1 = text
constexpr std::uint32_t kMsgError = 0x38;
constexpr std::uint32_t kMsgText = 0x3C;    // char[512], UTF-8
constexpr std::uint32_t kMsgOptions = 0x23C;
constexpr std::uint32_t kMsgButton = 0x240; // answer: 1 = yes/OK, 2 = no, 3 = back
constexpr std::uint32_t kOptYesNo = 0x10, kOptOk = 0x20, kOptNoBack = 0x80, kOptDefaultNo = 0x100;

struct MessageState {
    bool yes_no = false, ok = false, can_back = true;
    int selected = 0;
    PadReader pad;
};

void message_view(Runtime &rt) {
    Dialogs &d = rt.state<Dialogs>();
    MessageState &msg = rt.state<MessageState>();
    DialogView v = d.view;
    v.selected = msg.selected;
    publish(rt, std::move(v));
}

void message_answer(Runtime &rt, std::uint32_t button) {
    Dialogs &d = rt.state<Dialogs>();
    rt.memory().store32(d.message.params + kMsgButton, button);
    d.message.status = kFinished;
    close_view(rt);
}

void message_action(Runtime &rt, Action a) {
    MessageState &msg = rt.state<MessageState>();
    const int count = msg.yes_no ? 2 : 1;
    switch (a) {
    case Action::Left:
    case Action::Up:
        if (msg.selected > 0) { --msg.selected; message_view(rt); }
        break;
    case Action::Right:
    case Action::Down:
        if (msg.selected + 1 < count) { ++msg.selected; message_view(rt); }
        break;
    case Action::Confirm:
    case Action::Done:
        if (msg.yes_no) message_answer(rt, msg.selected == 0 ? 1u : 2u);
        else message_answer(rt, msg.ok ? 1u : 3u);
        break;
    case Action::Cancel:
        if (msg.can_back) message_answer(rt, 3u);
        break;
    default: break;
    }
}

void MsgDialogInitStart(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    MessageState &msg = rt.state<MessageState>();
    if (d.message.status != kNone) {
        ret(ctx, kErrorBusy);
        return;
    }
    auto &mem = rt.memory();
    d.message.params = arg(ctx, 0);
    const std::uint32_t p = d.message.params;
    const std::uint32_t mode = mem.load32(p + kMsgMode), options = mem.load32(p + kMsgOptions);
    const std::uint32_t error = mem.load32(p + kMsgError);
    std::string text = read_string(rt, p + kMsgText, 512);
    std::fprintf(stderr, "[hle] message dialog (mode %u, options %X, error %08X): \"%s\"\n", mode, options, error,
                 text.c_str());
    mem.store32(p + kResultOffset, 0);
    msg = {};
    msg.yes_no = (options & kOptYesNo) != 0;
    msg.ok = !msg.yes_no && (options & kOptOk) != 0;
    msg.can_back = (options & kOptNoBack) == 0;
    msg.selected = msg.yes_no && (options & kOptDefaultNo) != 0 ? 1 : 0;
    d.message.status = kInit;
    if (!interactive(rt)) {
        // A player who accepts: "yes" to questions, OK to notices, "back" when that is the only button.
        mem.store32(p + kMsgButton, msg.yes_no || msg.ok ? 1u : 3u);
        ret(ctx, 0);
        return;
    }
    DialogView v;
    v.kind = DialogView::Kind::Message;
    if (mode == 0 && error == 0x80110307u) { // no data to load: Freedom's first start
        v.message = "There is no saved data yet.";
    } else if (mode == 0) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "An error occurred (%08X).", error);
        v.message = buf;
        v.error = true;
    } else {
        v.message = std::move(text);
    }
    if (msg.yes_no) v.buttons = {"Yes", "No"};
    else v.buttons = {msg.ok ? "OK" : "Back"};
    v.selected = msg.selected;
    v.hint = msg.can_back ? "Confirm  \xC2\xB7  Back" : "Confirm";
    publish(rt, std::move(v));
    msg.pad.reset(rt);
    ret(ctx, 0);
}

void MsgDialogUpdate(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    MessageState &msg = rt.state<MessageState>();
    if (d.message.status == kInit || d.message.status == kRunning) {
        if (!interactive(rt)) {
            d.message.status = kFinished;
        } else {
            for (const Action a : msg.pad.read(rt)) {
                if (d.message.status != kFinished) message_action(rt, a);
            }
        }
    }
    ret(ctx, 0);
}
void MsgDialogGetStatus(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    ret(ctx, get_status(d.message));
}
void MsgDialogShutdownStart(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    if (d.message.status == kInit || d.message.status == kRunning) close_view(rt); // the game closed it itself
    d.message.status = kShutdown;
    ret(ctx, 0);
}

// ---------------------------------------------------------------- on-screen keyboard

constexpr std::uint32_t kOskFieldCount = 0x30, kOskFields = 0x34, kOskFieldSize = 0x34;
constexpr std::uint32_t kFieldDesc = 28, kFieldInText = 32, kFieldCapacity = 36, kFieldOutText = 40, kFieldResult = 44,
                        kFieldLimit = 48;
constexpr std::uint32_t kOskCancelled = 1, kOskChanged = 2; // 0: no answer yet

const std::vector<std::string> kGrid = {
    "1234567890", "ABCDEFGHIJ", "KLMNOPQRST", "UVWXYZ-_.!", "abcdefghij", "klmnopqrst", "uvwxyz'&?#", "\x01\x02\x04\x03",
};

struct OskState {
    std::uint32_t field = 0, count = 0;
    std::u16string initial; // the field's text when it opened
    std::string text;       // ASCII
    std::string shown;      // `text` as it stood when the field opened
    std::size_t max = 0;
    std::string desc;
    int row = 1, col = 0;
    PadReader pad;
};

std::uint32_t osk_field_address(Runtime &rt, std::uint32_t index) {
    Dialogs &d = rt.state<Dialogs>();
    return rt.memory().load32(d.osk.params + kOskFields) + index * kOskFieldSize;
}

void osk_view(Runtime &rt) {
    OskState &kb = rt.state<OskState>();
    DialogView v;
    v.kind = DialogView::Kind::Keyboard;
    v.title = kb.desc.empty() ? "Enter text" : kb.desc;
    v.text = kb.text;
    v.max_length = kb.max;
    v.grid = kGrid;
    v.grid_row = kb.row;
    v.grid_col = kb.col;
#if !defined(__ANDROID__) // a touch screen has no Enter or Esc
    v.hint = "Type or pick keys  \xC2\xB7  Enter: done  \xC2\xB7  Esc: cancel";
#endif
    publish(rt, std::move(v));
}

// Opens field `index` for editing (or finishes the dialog after the last one).
void osk_open_field(Runtime &rt, std::uint32_t index) {
    Dialogs &d = rt.state<Dialogs>();
    OskState &kb = rt.state<OskState>();
    auto &mem = rt.memory();
    if (index >= kb.count) {
        d.osk.status = kFinished;
        close_view(rt);
        return;
    }
    kb.field = index;
    const std::uint32_t f = osk_field_address(rt, index);
    const std::uint32_t intext = mem.load32(f + kFieldInText), capacity = mem.load32(f + kFieldCapacity);
    const std::uint32_t limit = mem.load32(f + kFieldLimit);
    kb.initial.clear();
    for (std::uint32_t j = 0; intext != 0 && j < 512; ++j) {
        const std::uint16_t c = mem.load16(intext + j * 2u);
        if (c == 0) break;
        kb.initial.push_back(static_cast<char16_t>(c));
    }
    kb.max = 512;
    if (limit != 0) kb.max = std::min<std::size_t>(kb.max, limit);
    if (capacity != 0) kb.max = std::min<std::size_t>(kb.max, capacity - 1u);
    kb.text.clear();
    for (const char16_t c : kb.initial) kb.text.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '?');
    if (kb.text.empty()) kb.text = rt.options().osk_default_text;
    if (kb.text.size() > kb.max) kb.text.resize(kb.max);
    kb.shown = kb.text;
    kb.desc = read_utf16(rt, mem.load32(f + kFieldDesc), 64);
    kb.row = 1;
    kb.col = 0;
    std::fprintf(stderr, "[hle] on-screen keyboard \"%s\" (up to %zu characters)\n", kb.desc.c_str(), kb.max);
}

void osk_store(Runtime &rt, const std::u16string &text, std::uint32_t result) {
    OskState &kb = rt.state<OskState>();
    auto &mem = rt.memory();
    const std::uint32_t f = osk_field_address(rt, kb.field);
    const std::uint32_t outtext = mem.load32(f + kFieldOutText);
    const std::size_t n = std::min(text.size(), kb.max);
    if (outtext != 0) {
        for (std::size_t j = 0; j < n; ++j) mem.store16(outtext + static_cast<std::uint32_t>(j) * 2u, text[j]);
        mem.store16(outtext + static_cast<std::uint32_t>(n) * 2u, 0);
    }
    mem.store32(f + kFieldResult, result);
}

void osk_finish_field(Runtime &rt, bool cancelled) {
    Dialogs &d = rt.state<Dialogs>();
    OskState &kb = rt.state<OskState>();
    if (cancelled) {
        osk_store(rt, kb.initial, kOskCancelled);
    } else {
        // A text left as it was keeps its own characters: the grid can only show ASCII. Confirming always answers "changed":
        // 0, "unchanged", is what a field holds before the player answers, and Portable 3rd takes it for that. It waited for
        // ever when a palico was hired with the name it had.
        const std::u16string out = !kb.initial.empty() && kb.text == kb.shown ? kb.initial : std::u16string(kb.text.begin(), kb.text.end());
        osk_store(rt, out, kOskChanged);
        std::fprintf(stderr, "[hle] on-screen keyboard -> \"%s\"\n", kb.text.c_str());
    }
    osk_open_field(rt, kb.field + 1);
    if (d.osk.status != kFinished) osk_view(rt);
}

void osk_type(Runtime &rt, char c) {
    OskState &kb = rt.state<OskState>();
    if (kb.text.size() < kb.max) kb.text.push_back(c);
}

void osk_action(Runtime &rt, Action a) {
    OskState &kb = rt.state<OskState>();
    switch (a) {
    case Action::Up: move_on_key_grid(kb.row, kb.col, DialogKey::Up); break;
    case Action::Down: move_on_key_grid(kb.row, kb.col, DialogKey::Down); break;
    case Action::Left: move_on_key_grid(kb.row, kb.col, DialogKey::Left); break;
    case Action::Right: move_on_key_grid(kb.row, kb.col, DialogKey::Right); break;
    case Action::Delete:
        if (!kb.text.empty()) kb.text.pop_back();
        break;
    case Action::Space: osk_type(rt, ' '); break;
    case Action::Done: osk_finish_field(rt, false); return;
    case Action::Cancel: osk_finish_field(rt, true); return;
    case Action::Confirm: {
        const char key = kGrid[static_cast<std::size_t>(kb.row)][static_cast<std::size_t>(kb.col)];
        if (key == '\x01') osk_type(rt, ' ');
        else if (key == '\x02') { if (!kb.text.empty()) kb.text.pop_back(); }
        else if (key == '\x03') { osk_finish_field(rt, false); return; }
        else if (key == '\x04') { osk_finish_field(rt, true); return; }
        else osk_type(rt, key);
        break;
    }
    default: return;
    }
    osk_view(rt);
}

void OskInitStart(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    OskState &kb = rt.state<OskState>();
    if (d.osk.status != kNone) {
        ret(ctx, kErrorBusy);
        return;
    }
    auto &mem = rt.memory();
    d.osk.params = arg(ctx, 0);
    mem.store32(d.osk.params + kResultOffset, 0);
    kb = {};
    kb.count = mem.load32(d.osk.params + kOskFields) == 0 ? 0 : std::min<std::uint32_t>(mem.load32(d.osk.params + kOskFieldCount), 16);
    d.osk.status = kInit;
    osk_open_field(rt, 0);
    if (!interactive(rt)) {
        // Every field gets its text as if typed and confirmed.
        while (d.osk.status != kFinished) osk_finish_field(rt, false);
        d.osk.status = kInit;
    } else if (d.osk.status != kFinished) {
        osk_view(rt);
        kb.pad.reset(rt);
    }
    ret(ctx, 0);
}
void OskUpdate(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    OskState &kb = rt.state<OskState>();
    if (d.osk.status == kInit || d.osk.status == kRunning) {
        if (!interactive(rt) || kb.field >= kb.count) {
            d.osk.status = kFinished;
        } else {
            for (const Action a : kb.pad.read(rt)) {
                if (d.osk.status == kInit || d.osk.status == kRunning) osk_action(rt, a);
            }
        }
    }
    ret(ctx, 0);
}
void OskGetStatus(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    ret(ctx, get_status(d.osk));
}
void OskShutdownStart(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    if (d.osk.status == kInit || d.osk.status == kRunning) close_view(rt);
    d.osk.status = kShutdown;
    ret(ctx, 0);
}

// ---------------------------------------------------------------- savedata dialog

struct SaveState {
    enum class Step { Idle, Choose, Confirm, Working } step = Step::Idle;
    SavedataPlan plan;
    int selected = 0;      // list row, or button in Confirm (0 = Yes)
    std::optional<std::string> chosen;
    std::uint64_t done_at = 0; // Working: when the progress view may close
    PadReader pad;
};

// The request being carried out off the game thread. Decrypting, encrypting, checking and writing a save takes long
// enough (MHFU's 1.4 MB: a few hundred ms on slower machines) that the game would stop for it; on the PSP the game also
// keeps running and asks the status until the work is done. The game leaves the request and its buffer alone until
// then, as on the PSP. Kept apart from SaveState: assigning a new one must not wait for it. A runtime that goes waits.
struct SaveJob {
    std::future<std::uint32_t> result;
    SavedataPlan::Action action = SavedataPlan::Action::Save;
    std::string toast_title; // empty: no notice when it is done
    std::string toast_message;

    [[nodiscard]] bool running() const { return result.valid(); }
    // True once the work is done (or there is none); then the notice is shown.
    bool finish(Runtime &rt, bool wait) {
        if (!result.valid()) return true;
        if (!wait && result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
        const std::uint32_t code = result.get();
        if (code == 0 && !toast_title.empty()) show_toast(rt, toast_title, toast_message);
        return true;
    }
};

void start_save_job(Runtime &rt, std::optional<std::string> chosen, SavedataPlan::Action action, std::string title,
                    std::string message) {
    SaveJob &job = rt.state<SaveJob>();
    job.finish(rt, true);
    job.action = action;
    job.toast_title = std::move(title);
    job.toast_message = std::move(message);
    const std::uint32_t params = rt.state<Dialogs>().savedata.params;
    job.result = std::async(std::launch::async, [&rt, params, chosen = std::move(chosen)] {
        return execute_savedata(rt, params, chosen);
    });
}

const char *verb(SavedataPlan::Action a) {
    return a == SavedataPlan::Action::Save ? "Save" : a == SavedataPlan::Action::Load ? "Load" : "Delete";
}

void save_list_view(Runtime &rt) {
    SaveState &save = rt.state<SaveState>();
    DialogView v;
    v.kind = DialogView::Kind::List;
    v.title = std::string(verb(save.plan.action)) + " game";
    for (const auto &s : save.plan.slots) {
        DialogView::Item item;
        if (s.exists) {
            item.title = s.title.empty() ? s.name : s.title;
            item.detail = s.detail;
            item.date = s.date;
        } else {
            item.title = "New save";
            item.detail = save.plan.new_title;
            item.is_new = true;
        }
        v.items.push_back(std::move(item));
    }
    v.selected = save.selected;
    v.hint = "Choose  \xC2\xB7  Back";
    publish(rt, std::move(v));
}

void save_confirm_view(Runtime &rt, const SavedataSlot &slot) {
    SaveState &save = rt.state<SaveState>();
    DialogView v;
    v.kind = DialogView::Kind::Message;
    const auto a = save.plan.action;
    v.title = std::string(verb(a)) + " game";
    if (a == SavedataPlan::Action::Save) v.message = slot.exists ? "Overwrite this saved data?" : "Save the game?";
    else if (a == SavedataPlan::Action::Load) v.message = "Load this saved data?";
    else v.message = "Delete this saved data? This cannot be undone.";
    v.error = a == SavedataPlan::Action::Delete;
    DialogView::Item item;
    item.title = slot.exists ? (slot.title.empty() ? slot.name : slot.title) : save.plan.new_title;
    item.detail = slot.exists ? slot.detail : save.plan.new_detail;
    item.date = slot.date;
    item.is_new = !slot.exists;
    v.items.push_back(std::move(item));
    v.buttons = {"Yes", "No"};
    v.selected = save.selected;
    v.hint = "Confirm  \xC2\xB7  Back";
    publish(rt, std::move(v));
}

void save_finish(Runtime &rt) {
    Dialogs &d = rt.state<Dialogs>();
    SaveState &save = rt.state<SaveState>();
    d.savedata.status = kFinished;
    save.step = SaveState::Step::Idle;
    if (save.plan.ui != SavedataPlan::Ui::Toast) close_view(rt); // a notice has no view of its own to close
    (void)rt;
}

void save_cancel(Runtime &rt) {
    Dialogs &d = rt.state<Dialogs>();
    rt.memory().store32(d.savedata.params + kResultOffset, kResultCancelled);
    save_finish(rt);
}

// Runs the request and shows the progress view for a moment (the PSP shows it while writing).
void save_run(Runtime &rt) {
    SaveState &save = rt.state<SaveState>();
    const auto a = save.plan.action;
    DialogView v;
    v.kind = DialogView::Kind::Progress;
    v.title = a == SavedataPlan::Action::Save ? "Saving..." : a == SavedataPlan::Action::Load ? "Loading..." : "Deleting...";
    v.message = a == SavedataPlan::Action::Save ? "Do not close the game." : "";
    publish(rt, std::move(v));
    start_save_job(rt, save.chosen, a,
                   a == SavedataPlan::Action::Save ? "Game saved" : a == SavedataPlan::Action::Load ? "Game loaded" : "Data deleted",
                   save.plan.new_title);
    save.step = SaveState::Step::Working;
    save.done_at = rt.now_us() + 600'000u;
}

const SavedataSlot &save_target(Runtime &rt) {
    SaveState &save = rt.state<SaveState>();
    const auto &slots = save.plan.slots;
    return slots[static_cast<std::size_t>(std::clamp(save.selected, 0, static_cast<int>(slots.size()) - 1))];
}

void save_action(Runtime &rt, Action a) {
    Dialogs &d = rt.state<Dialogs>();
    SaveState &save = rt.state<SaveState>();
    switch (save.step) {
    case SaveState::Step::Choose: {
        const int count = static_cast<int>(save.plan.slots.size());
        if (a == Action::Up && save.selected > 0) { --save.selected; save_list_view(rt); }
        else if (a == Action::Down && save.selected + 1 < count) { ++save.selected; save_list_view(rt); }
        else if (a == Action::Cancel) save_cancel(rt);
        else if (a == Action::Confirm || a == Action::Done) {
            const SavedataSlot &slot = save_target(rt);
            save.chosen = slot.name;
            if (save.plan.action == SavedataPlan::Action::Load) {
                save_run(rt); // choosing what to load is the confirmation
            } else {
                const SavedataSlot copy = slot;
                save.plan.slots = {copy};
                save.selected = 0;
                save.step = SaveState::Step::Confirm;
                save_confirm_view(rt, copy);
            }
        }
        break;
    }
    case SaveState::Step::Confirm:
        if ((a == Action::Left || a == Action::Up) && save.selected > 0) { save.selected = 0; save_confirm_view(rt, save_target(rt)); }
        else if ((a == Action::Right || a == Action::Down) && save.selected == 0) {
            save.selected = 1;
            DialogView v = d.view;
            v.selected = 1;
            publish(rt, std::move(v));
        } else if (a == Action::Cancel) save_cancel(rt);
        else if (a == Action::Confirm || a == Action::Done) {
            if (save.selected == 0) save_run(rt);
            else save_cancel(rt);
        }
        break;
    default: break;
    }
}

void SavedataInitStart(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    SaveState &save = rt.state<SaveState>();
    if (d.savedata.status != kNone) {
        ret(ctx, kErrorBusy);
        return;
    }
    d.savedata.params = arg(ctx, 0);
    d.savedata.status = kInit;
    save = {};
    SavedataPlan plan = savedata_plan(rt, d.savedata.params);
    // Without dialogs every request answers for itself; autosave and autoload still run off the game thread, silently.
    if (!interactive(rt) && plan.ui != SavedataPlan::Ui::Toast) plan = {};
    const bool missing = plan.ui == SavedataPlan::Ui::Confirm && plan.action != SavedataPlan::Action::Save &&
                         (plan.slots.empty() || !plan.slots[0].exists);
    if (plan.ui == SavedataPlan::Ui::None || missing ||
        (plan.ui == SavedataPlan::Ui::List && plan.slots.empty())) {
        // Sizes, listings, or nothing to load/delete: no question to ask, the request answers for itself.
        execute_savedata(rt, d.savedata.params);
        ret(ctx, 0);
        return;
    }
    if (plan.ui == SavedataPlan::Ui::Toast) {
        // Autosave and autoload: no question, the work goes on while the game runs (SavedataUpdate finishes it).
        const char *title = !interactive(rt)                          ? ""
                            : plan.action == SavedataPlan::Action::Save ? "Saved"
                            : plan.action == SavedataPlan::Action::Load ? "Loaded"
                                                                        : "";
        start_save_job(rt, std::nullopt, plan.action, title, plan.new_title);
        save.plan.ui = SavedataPlan::Ui::Toast;
        save.step = SaveState::Step::Working;
        save.done_at = 0;
        ret(ctx, 0);
        return;
    }
    save.plan = std::move(plan);
    save.pad.reset(rt);
    if (save.plan.ui == SavedataPlan::Ui::List) {
        save.step = SaveState::Step::Choose;
        save.selected = save.plan.focus;
        save_list_view(rt);
    } else {
        save.step = SaveState::Step::Confirm;
        save_confirm_view(rt, save.plan.slots[0]);
    }
    ret(ctx, 0);
}

void SavedataUpdate(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    SaveState &save = rt.state<SaveState>();
    SaveJob &job = rt.state<SaveJob>();
    if (d.savedata.status == kInit || d.savedata.status == kRunning) {
        if (save.step == SaveState::Step::Idle) {
            d.savedata.status = kFinished;
        } else if (save.step == SaveState::Step::Working) {
            if (job.finish(rt, false) && rt.now_us() >= save.done_at) save_finish(rt);
        } else {
            for (const Action a : save.pad.read(rt)) {
                if (save.step == SaveState::Step::Choose || save.step == SaveState::Step::Confirm) save_action(rt, a);
            }
        }
    }
    ret(ctx, 0);
}
void SavedataGetStatus(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    ret(ctx, get_status(d.savedata));
}
void SavedataShutdownStart(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    SaveState &save = rt.state<SaveState>();
    SaveJob &job = rt.state<SaveJob>();
    job.finish(rt, true); // a game that ends the dialog early still gets its save written first
    if (save.step != SaveState::Step::Idle) close_view(rt);
    save.step = SaveState::Step::Idle;
    d.savedata.status = kShutdown;
    ret(ctx, 0);
}

// ---------------------------------------------------------------- network configuration (no UI: always "connected")

// SceUtilityNetconfParam: the common header (0x30 bytes), then the action and a pointer to {groupName[8], timeout}.
constexpr std::uint32_t kNetconfAction = 0x30, kNetconfData = 0x34;
constexpr std::uint32_t kNetconfConnectAdhoc = 2, kNetconfCreateAdhoc = 4, kNetconfJoinAdhoc = 5;
constexpr std::uint32_t kDialogResultAbort = 1;
constexpr std::uint64_t kNetconfAdhocTimeoutUs = 15'000'000; // as long as the ad hoc servers wait for a client to join
struct NetconfState {
    bool adhoc = false;
    std::uint64_t started = 0;
};

void NetconfInitStart(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    NetconfState &nc = rt.state<NetconfState>();
    d.netconf.params = arg(ctx, 0);
    rt.memory().store32(d.netconf.params + kResultOffset, 0);
    d.netconf.status = kInit;
    nc.adhoc = false;
    const std::uint32_t action = rt.memory().load32(d.netconf.params + kNetconfAction);
    if (action == kNetconfConnectAdhoc || action == kNetconfCreateAdhoc || action == kNetconfJoinAdhoc) {
        // Joining a group of the ad hoc network: the dialog stays until the library is in it (or gives up).
        const std::uint32_t data = rt.memory().load32(d.netconf.params + kNetconfData);
        adhoc::GroupName group{};
        for (std::uint32_t i = 0; data != 0 && i < group.size(); ++i) group[i] = static_cast<char>(rt.memory().load8(data + i));
        auto &library = net_adhocctl(rt);
        nc.adhoc = true;
        nc.started = rt.now_us();
        net_trace(("network configuration: join the ad hoc group " + adhoc::printable(group) + " (action " +
                   std::to_string(action) + ")").c_str());
        if (!library.initialized() || !library.online() || library.connect(group) != 0) {
            // No ad hoc library, no server to reach, or already in a group: the dialog reports failure at its first update.
            nc.started = 0;
        }
    }
    ret(ctx, 0);
}
void NetconfUpdate(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    NetconfState &nc = rt.state<NetconfState>();
    if (d.netconf.status == kRunning || d.netconf.status == kInit) {
        if (!nc.adhoc) {
            d.netconf.status = kFinished;
        } else {
            auto &library = net_adhocctl(rt);
            if (library.state() == adhoc::State::Connected) {
                net_trace("network configuration: connected");
                d.netconf.status = kFinished;
            } else if (nc.started == 0 || rt.now_us() - nc.started > kNetconfAdhocTimeoutUs) {
                net_trace("network configuration: could not connect");
                rt.memory().store32(d.netconf.params + kResultOffset, kDialogResultAbort);
                d.netconf.status = kFinished;
            }
        }
    }
    ret(ctx, 0);
}
void NetconfGetStatus(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    ret(ctx, get_status(d.netconf));
}
void NetconfShutdownStart(Runtime &rt, Context &ctx) {
    Dialogs &d = rt.state<Dialogs>();
    d.netconf.status = kShutdown;
    ret(ctx, 0);
}

const HleFunction kFunctions[] = {
    {"sceUtility", 0x50C4CD57u, "sceUtilitySavedataInitStart", &SavedataInitStart},
    {"sceUtility", 0xD4B95FFBu, "sceUtilitySavedataUpdate", &SavedataUpdate},
    {"sceUtility", 0x8874DBE0u, "sceUtilitySavedataGetStatus", &SavedataGetStatus},
    {"sceUtility", 0x9790B33Cu, "sceUtilitySavedataShutdownStart", &SavedataShutdownStart},
    {"sceUtility", 0x2AD8E239u, "sceUtilityMsgDialogInitStart", &MsgDialogInitStart},
    {"sceUtility", 0x95FC253Bu, "sceUtilityMsgDialogUpdate", &MsgDialogUpdate},
    {"sceUtility", 0x9A1C91D7u, "sceUtilityMsgDialogGetStatus", &MsgDialogGetStatus},
    {"sceUtility", 0x67AF3428u, "sceUtilityMsgDialogShutdownStart", &MsgDialogShutdownStart},
    {"sceUtility", 0xF6269B82u, "sceUtilityOskInitStart", &OskInitStart},
    {"sceUtility", 0x4B85C861u, "sceUtilityOskUpdate", &OskUpdate},
    {"sceUtility", 0xF3F76017u, "sceUtilityOskGetStatus", &OskGetStatus},
    {"sceUtility", 0x3DFAEBA9u, "sceUtilityOskShutdownStart", &OskShutdownStart},
    {"sceUtility", 0x4DB1E739u, "sceUtilityNetconfInitStart", &NetconfInitStart},
    {"sceUtility", 0x91E70E35u, "sceUtilityNetconfUpdate", &NetconfUpdate},
    {"sceUtility", 0x6332AA39u, "sceUtilityNetconfGetStatus", &NetconfGetStatus},
    {"sceUtility", 0xF88155F6u, "sceUtilityNetconfShutdownStart", &NetconfShutdownStart},
};

} // namespace

void finish_save(Runtime &rt) { rt.state<SaveJob>().finish(rt, true); }

std::span<const HleFunction> utility_functions() { return kFunctions; }

} // namespace mhf::psp::hle

namespace mhf::psp {

const DialogView &current_dialog(Runtime &rt) {
    using namespace hle;
    Dialogs &d = rt.state<Dialogs>();
    if (d.view.kind != DialogView::Kind::None) return d.view;
    if (d.toast.kind != DialogView::Kind::None && rt.now_us() >= d.toast_until) {
        d.toast = {};
        d.toast.version = ++d.version;
    }
    return d.toast.kind != DialogView::Kind::None ? d.toast : d.view;
}

const std::vector<std::string> &dialog_key_grid() { return hle::kGrid; }

void move_on_key_grid(int &row, int &col, DialogKey direction) {
    const auto &grid = hle::kGrid;
    const auto length = [&](int r) { return static_cast<int>(grid[static_cast<std::size_t>(r)].size()); };
    const int rows = static_cast<int>(grid.size()), from = length(row);
    switch (direction) {
    case DialogKey::Left: col = (col + from - 1) % from; return;
    case DialogKey::Right: col = (col + 1) % from; return;
    case DialogKey::Up: row = (row + rows - 1) % rows; break;
    case DialogKey::Down: row = (row + 1) % rows; break;
    default: return;
    }
    const int to = length(row); // rows of another length: the key below or above, by its place in the row
    if (from != to) col = std::min(to - 1, (col * to + from / 2) / from);
}

void dialog_key(Runtime &rt, DialogKey key) {
    using namespace hle;
    Dialogs &d = rt.state<Dialogs>();
    SaveState &save = rt.state<SaveState>();
    const bool keyboard = d.view.kind == DialogView::Kind::Keyboard;
    Action a = Action::None;
    switch (key) {
    case DialogKey::Enter: a = keyboard ? Action::Done : Action::Confirm; break;
    case DialogKey::Escape: a = Action::Cancel; break;
    case DialogKey::Backspace: a = keyboard ? Action::Delete : Action::None; break;
    case DialogKey::Left: a = Action::Left; break;
    case DialogKey::Right: a = Action::Right; break;
    case DialogKey::Up: a = Action::Up; break;
    case DialogKey::Down: a = Action::Down; break;
    }
    if (a == Action::None) return;
    if (keyboard && (d.osk.status == kInit || d.osk.status == kRunning)) {
        // Arrow keys move the text caret on a PC keyboard; here they move over the key grid like the d-pad.
        osk_action(rt, a);
    } else if (d.view.kind == DialogView::Kind::Message && (d.message.status == kInit || d.message.status == kRunning) &&
               save.step == SaveState::Step::Idle) {
        message_action(rt, a);
    } else if (save.step == SaveState::Step::Choose || save.step == SaveState::Step::Confirm) {
        save_action(rt, a);
    }
}

void dialog_text(Runtime &rt, const std::string &utf8) {
    using namespace hle;
    Dialogs &d = rt.state<Dialogs>();
    if (d.view.kind != DialogView::Kind::Keyboard || !(d.osk.status == kInit || d.osk.status == kRunning)) return;
    for (const char c : utf8) {
        if (c >= 0x20 && c < 0x7F) osk_type(rt, c); // the game's name fields are ASCII; other characters are dropped
    }
    osk_view(rt);
}

void dialog_pick(Runtime &rt, int choice) {
    using namespace hle;
    Dialogs &d = rt.state<Dialogs>();
    MessageState &msg = rt.state<MessageState>();
    OskState &kb = rt.state<OskState>();
    SaveState &save = rt.state<SaveState>();
    if (choice < 0) return;
    if (d.view.kind == DialogView::Kind::Keyboard && (d.osk.status == kInit || d.osk.status == kRunning)) {
        const int row = choice / kDialogKeyRow, col = choice % kDialogKeyRow;
        if (row >= static_cast<int>(kGrid.size()) || col >= static_cast<int>(kGrid[static_cast<std::size_t>(row)].size())) return;
        kb.row = row;
        kb.col = col;
        osk_action(rt, Action::Confirm);
    } else if (d.view.kind == DialogView::Kind::Message && (d.message.status == kInit || d.message.status == kRunning) &&
               save.step == SaveState::Step::Idle) {
        msg.selected = std::min(choice, msg.yes_no ? 1 : 0);
        message_action(rt, Action::Confirm);
    } else if (save.step == SaveState::Step::Confirm) {
        save.selected = std::min(choice, 1);
        save_action(rt, Action::Confirm);
    } else if (save.step == SaveState::Step::Choose && choice < static_cast<int>(save.plan.slots.size())) {
        save.selected = choice;
        save_action(rt, Action::Confirm);
    }
}

bool dialog_wants_text(Runtime &rt) {
    return rt.state<hle::Dialogs>().view.kind == DialogView::Kind::Keyboard;
}

} // namespace mhf::psp
