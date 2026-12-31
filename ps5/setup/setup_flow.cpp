// SPDX-License-Identifier: GPL-3.0-or-later
#include "setup_flow.hpp"

#include "setup_screen.hpp"
#include "start_guard.hpp"

#include "files.hpp"

#include <algorithm>
#include <cctype>
#include <exception>
#include <fstream>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace mhf::ps5 {

namespace fs = std::filesystem;
using namespace psp::setup;

namespace {

fs::path path_of(const std::string &text) { return fs::path(std::u8string(text.begin(), text.end())); }

// In setup.txt, where else a pack's path is. Without a strength it is from version 1.1.2 or before (unnamed_strength).
constexpr const char *kSharp = "sharpened";
constexpr std::array<const char *, 2> kSharpNamed{"sharpened detailed", "sharpened soft"};
// "sharp.behind.<disc>", made while the game plays: "yes detailed"; or with this, when it goes on with what was chosen: "only made soft".
constexpr const char *kOnlyMade = "only made";
constexpr std::array<SharpStrength, 2> kStrengths{SharpStrength::detailed, SharpStrength::soft};

std::size_t at(SharpStrength strength) { return static_cast<std::size_t>(strength); }

std::string behind_text(SharpStrength strength, bool use) { return std::string(use ? "yes" : kOnlyMade) + (strength == SharpStrength::soft ? " soft" : " detailed"); }

std::optional<SharpStrength> strength_of(const std::string &chosen, const fs::path &folder) {
    if (chosen == kSharp) return unnamed_strength(folder);
    for (const SharpStrength s : kStrengths) {
        if (chosen == kSharpNamed[at(s)]) return s;
    }
    return std::nullopt;
}

std::string plain(std::string_view text) {
    std::string id;
    for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) != 0) id += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return id;
}

bool inside(const fs::path &file, const fs::path &folder) {
    const fs::path way = file.lexically_relative(folder);
    return !way.empty() && *way.begin() != "..";
}

} // namespace

SharpStrength unnamed_strength(const fs::path &folder) {
    std::error_code ec;
    const bool old = fs::is_regular_file(folder / "sharpened-2.zip", ec) || fs::is_regular_file(folder / "sharpened-2.zip.part", ec);
    return old && !fs::is_regular_file(folder / "sharpened-4.zip", ec) ? SharpStrength::soft : SharpStrength::detailed;
}

std::string named_disc(std::string_view text, const std::vector<std::string> &discs) {
    const std::string id = plain(text);
    for (const std::string &disc : discs) {
        const std::string_view region = disc.starts_with("ULUS") ? "US" : disc.starts_with("ULES") ? "EU" : "";
        if (!id.empty() && (id == disc || id == region)) return disc;
    }
    return {};
}

SetupFlow::SetupFlow(SetupOptions options, GameCode &code) : options_(std::move(options)), code_(code), remembered_(Remembered::load(options_.data / "setup.txt")) {
    if (options_.afresh) std::erase_if(remembered_.values, [](const auto &v) { return v.first.starts_with("disc."); });
}

void SetupFlow::log(const std::string &line) const {
    if (options_.log) options_.log(line);
}

bool SetupFlow::plays(const std::string &disc) const { return std::find(options_.discs.begin(), options_.discs.end(), disc) != options_.discs.end(); }

std::string SetupFlow::wanted() const {
    if (std::string disc = named_disc(options_.asked, options_.discs); !disc.empty()) return disc;
    std::string line;
    if (std::ifstream file(options_.data / "disc.txt"); file) {
        while (plain(line).empty() && std::getline(file, line)) {} // the first line that says something
    }
    return named_disc(line, options_.discs);
}

namespace {
std::string how_far(const Findings &found, const SearchLimits &limits, const std::atomic<bool> *stop, Search::Clock::time_point since) {
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Search::Clock::now() - since).count();
    std::string text = std::to_string(found.looked_at) + " entries in " + std::to_string(ms) + " ms";
    if (!found.cut_short) return text + ", all";
    if (stop != nullptr && stop->load()) return text + ", stopped";
    return text + (found.looked_at >= limits.entries ? ", ended by the limit of entries" : ", ended by the limit of time");
}
} // namespace

Findings SetupFlow::look(bool wide, const SearchLimits &limits, const std::atomic<bool> *stop, Search::Clock::time_point now) {
    const auto since = Search::Clock::now();
    drives_ = options_.drives ? options_.drives() : SetupDrives{};
    Findings found = search_.look(usual_places({options_.data, options_.package_data, drives_.drives}, wide), limits, stop, now);
    // Our own are no find, also another release's or an older version's, and half a one is no mistake of the player's.
    std::erase_if(found.packs, [&](const PackHit &p) { return inside(p.path, options_.data / "games") && shown(p.path.filename()).starts_with(kSharp); });
    for (DiscHit &d : found.discs) {
        if (d.state == DiscState::ready && !plays(d.disc_id)) d.state = DiscState::other_version;
    }
    std::string seen = std::to_string(found.packs.size()) + " texture packs, discs:";
    for (const DiscHit &d : found.discs) {
        constexpr const char *kStates[] = {"ready", "copying", "incomplete", "other game", "other version", "compressed", "archived", "unreadable"};
        constexpr const char *kMedia[] = {"internal", "M.2", "USB"};
        seen += " " + (d.disc_id.empty() ? std::string("?") : d.disc_id) + " " + kStates[static_cast<int>(d.state)] + " (" + kMedia[static_cast<int>(d.medium)] + ")";
    }
    if (!drives_.visible) seen += ", no drives visible";
    if (seen != last_seen_) log("setup: found " + seen + "; " + (wide ? "everywhere, " : "usual folders, ") + how_far(found, limits, stop, since)); // not every two seconds
    last_seen_ = std::move(seen);
    return found;
}

// The first look: the usual folders, then the drives. With a disc in hand the drives are only looked at for a short time (their upper folders
// come first): the player does not wait for a full drive. With everything there is to find in hand, not at all.
Findings SetupFlow::first_look(bool choose, const std::atomic<bool> *stop) {
    const auto now = Search::Clock::now(); // the same for both: a file is only "not growing" after some time
    Findings found = look(false, {}, stop, now);
    SearchLimits limits;
    const auto have = [&](const std::string &disc) {
        return std::any_of(found.discs.begin(), found.discs.end(), [&](const DiscHit &d) { return d.state == DiscState::ready && d.disc_id == disc; });
    };
    if (!choose && std::any_of(options_.discs.begin(), options_.discs.end(), have)) {
        const bool all = std::all_of(options_.discs.begin(), options_.discs.end(), [&](const std::string &disc) { return have(disc) && !packs_for(found, disc).empty(); });
        if (all) return found;
        limits.time = std::chrono::duration_cast<std::chrono::milliseconds>(Search::Clock::now() - now) + std::chrono::seconds(2);
    }
    return look(true, limits, stop, now);
}

void SetupFlow::count_places(const std::atomic<bool> *stop) const {
    constexpr const char *kMedia[] = {"internal", "M.2", "USB"};
    for (const Place &place : usual_places({options_.data, options_.package_data, drives_.drives}, true)) {
        std::error_code ec;
        if (!fs::is_directory(place.folder, ec)) continue;
        Search search;
        const auto since = Search::Clock::now();
        const Findings found = search.look({place}, {}, stop);
        log("setup: place " + shown(place.folder) + " (" + kMedia[static_cast<int>(place.medium)] + ", " + std::to_string(place.depth) + " deep): " + how_far(found, {}, stop, since));
    }
}

std::vector<PackHit> SetupFlow::packs_for(const Findings &found, const std::string &disc) const {
    std::vector<PackHit> packs;
    for (const PackHit &p : found.packs) {
        if (best_pack({p}, disc) != nullptr) packs.push_back(p);
    }
    return packs;
}

bool SetupFlow::new_pack(const std::vector<PackHit> &packs, const std::string &disc) const {
    const auto &values = remembered_.values;
    const std::string key = "textures." + disc;
    if (!values.contains(key)) { // nothing decided: only the one in the app's own folder for this disc needs no question
        return !packs.empty() && !(packs.size() == 1 && packs[0].path == options_.data / "textures" / disc);
    }
    return std::any_of(packs.begin(), packs.end(), [&](const PackHit &p) {
        for (int i = 0;; ++i) {
            const auto known = values.find(key + ".seen" + std::to_string(i));
            if (known == values.end()) return true;
            if (known->second == shown(p.path)) return false;
        }
    });
}

SetupErrorCode SetupFlow::pack_problem(const Findings &found, const std::string &disc) const {
    if (!packs_for(found, disc).empty()) return SetupErrorCode::none;
    for (PackHit p : found.packs) {
        if (const SetupErrorCode problem = explain(p).code; problem != SetupErrorCode::none) {
            p.problem = SetupErrorCode::none;
            if (best_pack({p}, disc) != nullptr) return problem; // not another game's
        }
    }
    return SetupErrorCode::none;
}

bool SetupFlow::offers_sharp(const std::vector<PackHit> &packs, const std::string &disc) const {
    const auto &values = remembered_.values;
    if ((sharp(SharpStrength::detailed) == nullptr && sharp(SharpStrength::soft) == nullptr) || values.contains("sharp.offered." + disc)) return false;
    const auto chosen = values.find("textures." + disc);
    return chosen != values.end() ? chosen->second.empty() : packs.empty(); // one in the app's own folder is used without a word
}

std::optional<SharpStrength> SetupFlow::chosen_sharp(const std::string &disc) const {
    const auto chosen = remembered_.values.find("textures." + disc);
    return chosen != remembered_.values.end() ? strength_of(chosen->second, options_.data / "games" / disc) : std::nullopt;
}

bool SetupFlow::sharp_made(SharpStrength strength, const std::string &disc) const {
    std::error_code ec;
    return sharp(strength) != nullptr && fs::is_regular_file(sharp(strength)->file(options_.data / "games" / disc), ec);
}

std::optional<SharpStrength> SetupFlow::wants_sharp(const std::string &disc) const {
    const auto strength = chosen_sharp(disc);
    return strength && sharp(*strength) != nullptr && !sharp_made(*strength, disc) ? strength : std::nullopt;
}

void SetupFlow::take_pack(const std::string &disc, const Findings &found, ReadyGame &game) {
    const auto chosen = remembered_.values.find("textures." + disc);
    const fs::path pack = chosen != remembered_.values.end() ? path_of(chosen->second) : options_.data / "textures" / disc;
    std::error_code ec;
    if (pack.empty()) return void(game.textures_problem = sharp_problem_); // the player wants none, or it was given up
    if (const auto strength = chosen_sharp(disc)) {
        if (sharp_made(*strength, disc)) game.textures = sharp(*strength)->file(options_.data / "games" / disc);
        game.textures_problem = sharp_problem_;
        return;
    }
    PackHit hit;
    if (fs::is_directory(pack, ec)) game.textures = pack;
    else if (!fs::is_regular_file(pack, ec)) game.textures_gone = chosen != remembered_.values.end();
    else if (search_.pack_at(pack, hit) && hit.problem == SetupErrorCode::none) game.textures = pack;
    else game.textures_problem = hit.problem == SetupErrorCode::none ? SetupErrorCode::pack_unreadable : hit.problem;
    if (game.textures.empty() && !game.textures_gone && game.textures_problem == SetupErrorCode::none) game.textures_problem = pack_problem(found, disc);
    if (game.textures_problem != SetupErrorCode::none) log(std::string("setup: the texture pack is not used: ") + name_of(game.textures_problem));
}

// Which of them was chosen here only says what the game starts with: the menu has both, also for who starts with the original textures.
void SetupFlow::both_packs(const std::string &disc, const Findings &found, ReadyGame &game) const {
    std::error_code ec;
    const auto behind = remembered_.values.find("sharp.behind." + disc);
    for (const SharpStrength s : kStrengths) {
        if (sharp(s) == nullptr) continue;
        ReadyGame::Sharp &one = game.sharp[at(s)];
        one.file = sharp(s)->file(options_.data / "games" / disc);
        one.made = sharp_made(s, disc);
        if (one.made || behind == remembered_.values.end()) continue;
        const std::string &how = behind->second;
        one.behind = how.ends_with(" soft") ? s == SharpStrength::soft : how.ends_with(" detailed") ? s == SharpStrength::detailed : s == unnamed_strength(options_.data / "games" / disc);
        one.use = !one.behind || !how.starts_with(kOnlyMade);
    }
    if (!game.textures.empty() && game.textures != game.sharp[0].file && game.textures != game.sharp[1].file) return void(game.pack = game.textures);
    const auto packs = packs_for(found, disc);
    if (const PackHit *best = best_pack(packs, disc); best != nullptr) game.pack = best->path;
    else if (const fs::path own = options_.data / "textures" / disc; fs::is_regular_file(own / "textures.ini", ec)) game.pack = own;
}

bool remember_sharp_wish(const fs::path &data, const std::string &disc, const fs::path &pack, SharpStrength strength, SharpWish wish) {
    Remembered remembered = Remembered::load(data / "setup.txt");
    auto &values = remembered.values;
    const std::string key = "textures." + disc, behind = "sharp.behind." + disc;
    if (wish == SharpWish::behind) values[behind] = behind_text(strength, true);
    else values.erase(behind);
    if (wish == SharpWish::before) {
        values[key] = kSharpNamed[at(strength)];
        values["sharp.offered." + disc] = "yes";
        if (!pack.empty() && !values.contains(key + ".seen0")) values[key + ".seen0"] = shown(pack);
    } else if (const auto chosen = values.find(key); chosen != values.end() && strength_of(chosen->second, data / "games" / disc) == strength) {
        chosen->second = pack.empty() ? "" : shown(pack); // else the next start makes them before the game
    }
    return remembered.save(data / "setup.txt");
}

ReadyGame SetupFlow::game_of(const Chosen &chosen, const Findings &found) {
    ReadyGame game;
    game.disc = chosen.disc;
    game.image = chosen.file;
    game.folder = options_.data / "games" / chosen.disc;
    game.executable = game.folder / "executable.elf";
    const auto icon = remembered_.values.find("icon");
    game.original_icon = icon != remembered_.values.end() && icon->second == "original";
    take_pack(chosen.disc, found, game);
    both_packs(chosen.disc, found, game);
    game.hdr = hdr_;
    game.textures_asked = asked_pack_ || sharpened_;
    return game;
}

std::optional<ReadyGame> SetupFlow::quick() {
    const KnownDisc known = known_disc(remembered_);
    constexpr const char *kStates[] = {"none", "the same", "changed", "gone"};
    if (known.state != KnownDisc::State::same || !plays(known.disc_id)) {
        log(std::string("setup: the last disc image: ") + kStates[static_cast<int>(known.state)]);
        return std::nullopt;
    }
    if (const std::string disc = wanted(); !disc.empty() && disc != known.disc_id) return std::nullopt;
    const Chosen last{known.file, known.disc_id};
    const fs::path folder = options_.data / "games" / last.disc, executable = folder / "executable.elf";
    std::error_code ec;
    if (!fs::is_regular_file(executable, ec) || !code_.ready(last.disc, folder, executable)) {
        log("setup: the last disc image is the same, its code is to be made");
        return std::nullopt;
    }
    if (code_.can_be_made_again() && failed_starts(folder) >= kFailedStarts) {
        log("setup: the last starts of the game ended early");
        return std::nullopt;
    }
    // A pack put there since: only the usual folders, and never long.
    SearchLimits short_look;
    short_look.entries = 5000;
    short_look.time = std::chrono::milliseconds(700);
    const Findings found = look(false, short_look, nullptr);
    if (const auto packs = packs_for(found, last.disc); new_pack(packs, last.disc) || offers_sharp(packs, last.disc) || wants_sharp(last.disc)) return std::nullopt;
    return game_of(last, found);
}

bool SetupFlow::wait(const SetupModel &model, std::chrono::milliseconds time) const {
    const auto end = std::chrono::steady_clock::now() + time;
    while (!model.stopped() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::min(time, std::chrono::milliseconds(50)));
    return !model.stopped();
}

SetupFlow::Outcome SetupFlow::tell(SetupModel &model, const SetupError &error, const fs::path &file) {
    if (error.code == SetupErrorCode::stopped || model.stopped()) return Outcome::stopped;
    log(std::string("setup: error ") + name_of(error.code)); // its words name the player's file: not for the log
    return model.failed(error, shown(file.filename())) ? Outcome::again : Outcome::stopped;
}

void SetupFlow::show_what_is_missing(SetupModel &model, const Findings &found) {
    for (const DiscHit &d : found.discs) {
        if (d.state == DiscState::copying) return model.receiving(d.size);
    }
    // Some other console's .iso somewhere on a drive is none of our business; in the app's own folder it is meant for us.
    Findings ours = found;
    const auto foreign = [this](const DiscHit &d) { return d.state == DiscState::unreadable && !inside(d.file, options_.data); };
    std::erase_if(ours.discs, foreign);
    if (const SetupError problem = problem_of(ours, true); problem && problem.code != SetupErrorCode::search_cut_short) {
        const auto file = std::find_if(ours.discs.begin(), ours.discs.end(), [&](const DiscHit &d) { return explain(d).code == problem.code; });
        return model.trouble(problem, file == ours.discs.end() ? "" : shown(file->file.filename()));
    }
    const bool others = std::any_of(found.discs.begin(), found.discs.end(), [](const DiscHit &d) { return d.state == DiscState::other_game; });
    model.no_disc({shown(options_.data / "games"), drives_.visible, !found.cut_short, others});
}

SetupFlow::Outcome SetupFlow::choose_disc(SetupModel &model, const Findings &found, bool choose, Chosen &chosen) {
    std::vector<const DiscHit *> ready; // one for each release, on the best drive
    for (const bool second_choice : {false, true}) {
        for (const DiscHit &d : found.discs) {
            if (d.state != DiscState::ready || declined_.contains(d.file) || bad_.contains(d.file) != second_choice) continue;
            if (std::none_of(ready.begin(), ready.end(), [&](const DiscHit *r) { return r->disc_id == d.disc_id; })) ready.push_back(&d);
        }
    }
    if (ready.empty()) return Outcome::again;
    std::size_t which = 0;
    if (ready.size() > 1) {
        const std::string want = wanted();
        const auto named = std::find_if(ready.begin(), ready.end(), [&](const DiscHit *r) { return r->disc_id == want; });
        if (named != ready.end()) which = static_cast<std::size_t>(named - ready.begin());
        if ((choose || named == ready.end()) && !asked_disc_) {
            SetupQuestion question{SetupQuestion::Kind::disc, {}, 0, static_cast<int>(which)};
            for (const DiscHit *r : ready) question.names.push_back(r->disc_id);
            const int answer = model.ask(std::move(question));
            if (answer < 0) return Outcome::stopped;
            which = static_cast<std::size_t>(answer);
            asked_disc_ = true;
            options_.asked.clear();
            if (!remember_disc(options_.data, ready[which]->disc_id)) log("setup: disc.txt could not be written");
        }
    }
    const DiscHit &d = *ready[which];
    chosen = {d.file, d.disc_id, d.medium, d.size};
    return Outcome::done;
}

SetupFlow::Outcome SetupFlow::choose_pack(SetupModel &model, const Findings &found, bool choose, const std::string &disc) {
    const std::vector<PackHit> packs = packs_for(found, disc);
    model.pack_trouble(pack_problem(found, disc)); // of an earlier turn: gone
    const fs::path folder = options_.data / "games" / disc;
    std::vector<SharpOffer> offers;
    for (const SharpStrength s : kStrengths) {
        if (sharp(s) != nullptr) offers.push_back({s, sharp(s)->minutes(), sharp(s)->bytes(), sharp_made(s, disc)});
    }
    if (packs.empty() && offers.empty()) return Outcome::done;
    if (asked_pack_ || (!choose && !new_pack(packs, disc) && !offers_sharp(packs, disc))) return Outcome::done;
    const std::string key = "textures." + disc;
    auto &values = remembered_.values;
    SetupQuestion question{SetupQuestion::Kind::textures, {}, 0, 0};
    const std::string before = values.contains(key) ? values[key] : packs.empty() ? kSharpNamed[0] : shown(best_pack(packs, disc)->path);
    const auto strength_before = strength_of(before, folder);
    if (before.empty() || strength_before) question.selected = static_cast<int>(packs.size());
    for (std::size_t i = 0; i < offers.size(); ++i) {
        if (strength_before == offers[i].strength) question.selected = static_cast<int>(packs.size() + i);
    }
    for (std::size_t i = 0; i < packs.size(); ++i) {
        const std::string path = shown(packs[i].path), name = shown(packs[i].path.filename());
        question.names.push_back(release_of(name) != nullptr ? path : name); // "ULUS10391" alone says nothing
        if (path == before) question.selected = static_cast<int>(i);
    }
    // Cross alone, all the way through: a pack of the player's own if there is one, else the detailed ones, and these at once.
    if (!offers.empty()) { // they come after the packs and before the originals; who wanted no pack before it was to be had starts there too
        question.offers = offers;
        question.folder = shown(options_.data / "textures");
        if (before.empty() && values.contains("sharp.offered." + disc)) question.selected += static_cast<int>(offers.size()); // the originals
    }
    const int answer = model.ask(std::move(question));
    if (answer < 0) return Outcome::stopped;
    const auto chosen = static_cast<std::size_t>(answer);
    const bool sharpened = chosen >= packs.size() && chosen < packs.size() + offers.size();
    asked_pack_ = true;
    std::erase_if(values, [&](const auto &v) { return v.first.starts_with(key); });
    if (!offers.empty()) values["sharp.offered." + disc] = "yes";
    values[key] = sharpened ? kSharpNamed[at(offers[chosen - packs.size()].strength)] : chosen < packs.size() ? shown(packs[chosen].path) : "";
    for (std::size_t i = 0; i < packs.size(); ++i) values[key + ".seen" + std::to_string(i)] = shown(packs[i].path);
    // Who chose something else is offered the first of them as well, while there is none at all.
    if (offers.empty() || (sharpened ? offers[chosen - packs.size()].made : std::any_of(offers.begin(), offers.end(), [](const SharpOffer &o) { return o.made; }))) return Outcome::done;
    const SharpOffer &offer = offers[sharpened ? chosen - packs.size() : 0];
    SetupQuestion when{SetupQuestion::Kind::make, {}, 0, 0};
    when.sharp = sharpened;
    when.minutes = offer.minutes;
    const int make = model.ask(std::move(when));
    if (make < 0) return Outcome::stopped;
    values.erase("sharp.behind." + disc);
    if (make == 1 && sharpened) make_behind(disc, offer.strength, packs);
    else if (make == 1) values["sharp.behind." + disc] = behind_text(offer.strength, false);
    return Outcome::done;
}

// The sharpened textures are what the player wants, and the game does not wait for them: until then a pack of theirs, if there is one.
void SetupFlow::make_behind(const std::string &disc, SharpStrength strength, const std::vector<PackHit> &packs) {
    const PackHit *best = best_pack(packs, disc);
    remembered_.values["textures." + disc] = best != nullptr ? shown(best->path) : "";
    remembered_.values["sharp.behind." + disc] = behind_text(strength, true);
}

SetupFlow::Outcome SetupFlow::copy_from_usb(SetupModel &model, Chosen &chosen) {
    const int answer = model.ask({SetupQuestion::Kind::usb_copy, {}, chosen.size, 0});
    if (answer < 0) return Outcome::stopped;
    if (answer != 0) {
        declined_.insert(chosen.file);
        return Outcome::again;
    }
    const fs::path to = copied_image(options_.data, chosen.disc);
    Control control;
    control.stop = &model.stopped();
    control.report = [&model](const SetupProgress &p) { model.progress(p); };
    for (;;) {
        const auto started = std::chrono::steady_clock::now();
        const SetupError error = copy_whole(chosen.file, to, control);
        std::error_code ec;
        if (!error) {
            const auto took = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            log("setup: copied " + std::to_string(chosen.size >> 20) + " MB from USB in " + std::to_string(static_cast<int>(took)) + " s");
            chosen.file = to;
            chosen.medium = Medium::internal;
            return Outcome::done;
        }
        if (error.code == SetupErrorCode::disc_gone && !fs::exists(chosen.file, ec)) { // and here once the drive is back
            log("setup: the USB drive is gone");
            model.drive_gone();
            while (!fs::exists(chosen.file, ec)) {
                if (!wait(model, options_.pause)) return Outcome::stopped;
            }
        } else {
            SetupError told = error;
            if (told.code == SetupErrorCode::disc_gone) told.code = SetupErrorCode::disc_unreadable; // it is there, and gives errors
            return tell(model, told, chosen.file);
        }
    }
}

// Asked once where the display takes HDR, and again with L1. The menu can turn it on and off as well: what it was left at is not
// known here, so the box starts at the last answer.
SetupFlow::Outcome SetupFlow::choose_hdr(SetupModel &model, bool choose) {
    const auto known = remembered_.values.find("hdr");
    if (hdr_ || !options_.hdr || (!choose && known != remembered_.values.end()) || !options_.hdr()) return Outcome::done;
    const int answer = model.ask({SetupQuestion::Kind::hdr, {}, 0, known != remembered_.values.end() && known->second == "on" ? 1 : 0});
    if (answer < 0) return Outcome::stopped;
    hdr_ = answer == 1;
    remembered_.values["hdr"] = *hdr_ ? "on" : "off";
    log(*hdr_ ? "setup: HDR on" : "setup: HDR off");
    return Outcome::done;
}

SetupFlow::Outcome SetupFlow::choose_icon(SetupModel &model, const Findings &found, bool choose, const std::string &disc) {
    const auto known = remembered_.values.find("icon");
    // Who has the app set up already and was never asked keeps its own icon.
    if (asked_icon_ || !options_.pack_has_icon) return Outcome::done;
    if (!choose && (known != remembered_.values.end() || (!asked_pack_ && known_disc(remembered_).state != KnownDisc::State::none))) return Outcome::done;
    ReadyGame game;
    take_pack(disc, found, game);
    if (game.textures.empty() || !options_.pack_has_icon(game.textures, disc)) return Outcome::done;
    const int answer = model.ask({SetupQuestion::Kind::icon, {}, 0, known != remembered_.values.end() && known->second == "original" ? 1 : 0});
    if (answer < 0) return Outcome::stopped;
    asked_icon_ = true;
    remembered_.values["icon"] = answer == 1 ? "original" : "own";
    log(answer == 1 ? "setup: the tile gets the game's original icon" : "setup: the tile keeps the app's icon");
    return Outcome::done;
}

SetupFlow::Outcome SetupFlow::set_up(SetupModel &model, SetupArtBox &art, const Chosen &chosen) {
    const fs::path folder = options_.data / "games" / chosen.disc, executable = folder / "executable.elf";
    const KnownDisc known = known_disc(remembered_);
    std::error_code ec;
    const bool have = fs::is_regular_file(executable, ec) && code_.ready(chosen.disc, folder, executable);
    if (have && known.state == KnownDisc::State::same && known.file == chosen.file) return Outcome::done;

    std::vector<SetupStep> steps{SetupStep::check_disc, SetupStep::decrypt};
    const std::vector<SetupStep> more = code_.steps(); // make() may leave the later ones out: the bar then ends early
    steps.insert(steps.end(), more.begin(), more.end());
    sharpen_named_ = wants_sharp(chosen.disc).has_value();
    if (sharpen_named_) steps.push_back(SetupStep::sharpen);
    model.begin(!have && known.state != KnownDisc::State::none && known.disc_id == chosen.disc, steps);
    auto since = std::chrono::steady_clock::now();
    std::optional<SetupStep> step;
    std::string times;
    const auto close_step = [&] { // what the bar's weights are to be set from
        const auto now = std::chrono::steady_clock::now();
        if (step) times += std::string(times.empty() ? "" : ", ") + name_of(*step) + " " + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - since).count()) + " ms";
        since = now;
    };
    std::mutex reporting; // make() may report from several threads
    Control control;
    control.stop = &model.stopped();
    control.report = [&](const SetupProgress &p) {
        if (p.step == SetupStep::done) return; // the end is this function's to say
        {
            const std::lock_guard lock(reporting);
            if (step != p.step) {
                close_step();
                step = p.step;
            }
        }
        model.progress(p);
    };
    PreparedDisc disc;
    SetupError error = options_.prepare(chosen.file, disc, control);
    if (!error) error = keep_executable(disc, executable);
    if (!error) {
        std::string note;
        if (auto pictures = load_setup_art(chosen.file, executable, note)) art.put(std::make_shared<const SetupArt>(std::move(*pictures)));
        else log("setup: no pictures of the game for the screen");
        error = code_.make(chosen.file, disc, folder, control);
    }
    close_step();
    log("setup: work " + times); // how long each was shown is the screen's to say (SetupWatch)
    if (error) {
        if (error.code == SetupErrorCode::disc_changed) bad_.insert(chosen.file); // another image of this release goes first now
        return tell(model, error, chosen.file);
    }
    return Outcome::done;
}

// The game itself is ready before this, whatever becomes of it.
SetupFlow::Outcome SetupFlow::sharpen(SetupModel &model, const Chosen &chosen) {
    const fs::path folder = options_.data / "games" / chosen.disc;
    if (!sharpen_named_) model.begin(false, {SetupStep::sharpen});
    Control control;
    control.stop = &model.sharpening_stopped();
    control.report = [&model](const SetupProgress &p) { model.progress(p); };
    const auto since = std::chrono::steady_clock::now();
    const SetupError error = sharp(*wants_sharp(chosen.disc))->make(chosen.file, folder / "executable.elf", folder, control, {});
    log("setup: textures " + std::string(name_of(error.code)) + " after " + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - since).count()) + " s");
    if (model.stopped()) return Outcome::stopped;
    if (!error) sharpened_ = true, remembered_.values.erase("sharp.behind." + chosen.disc);
    if (error && error.code != SetupErrorCode::stopped) sharp_problem_ = error.code;
    if (error.code == SetupErrorCode::textures_failed) remembered_.values["textures." + chosen.disc] = ""; // it would fail again at every start
    return Outcome::done;
}

bool SetupFlow::run(SetupModel &model, SetupArtBox &art, bool choose, ReadyGame &game) {
    try {
        model.searching();
        bool news = true; // something of ours lies outside the usual folders: keep looking there
        for (int turn = 0; !model.stopped(); ++turn) {
            const KnownDisc known = known_disc(remembered_);
            const std::string want = wanted();
            DiscHit there;
            const bool use_known = !choose && (known.state == KnownDisc::State::same || known.state == KnownDisc::State::changed) && plays(known.disc_id) &&
                                   (want.empty() || want == known.disc_id) && !bad_.contains(known.file) && search_.disc_at(known.file, there) &&
                                   there.state == DiscState::ready && there.disc_id == known.disc_id;
            const Findings found = turn == 0 && !use_known ? first_look(choose, &model.stopped()) : look(!use_known && (news || turn % 5 == 0), {}, &model.stopped());
            if (turn == 0 && options_.count_places) count_places(&model.stopped());
            news = std::any_of(found.discs.begin(), found.discs.end(), [](const DiscHit &d) { return d.state != DiscState::other_game; });
            Chosen chosen{known.file, known.disc_id, Medium::internal, there.size};
            Outcome outcome = use_known ? Outcome::done : choose_disc(model, found, choose, chosen);
            if (outcome == Outcome::stopped) return false;
            if (outcome == Outcome::again) {
                show_what_is_missing(model, found);
                if (!wait(model, options_.pause)) return false;
                continue;
            }
            // Everything there is to ask comes before the long part: the player may walk away then.
            if (outcome = choose_pack(model, found, choose, chosen.disc); outcome == Outcome::stopped) return false;
            if (outcome = choose_icon(model, found, choose, chosen.disc); outcome == Outcome::stopped) return false;
            if (outcome = choose_hdr(model, choose); outcome == Outcome::stopped) return false;
            if (const fs::path folder = options_.data / "games" / chosen.disc; code_.can_be_made_again() && failed_starts(folder) >= kFailedStarts) {
                const int answer = model.ask({SetupQuestion::Kind::anew, {}, 0, 0});
                if (answer < 0) return false;
                if (answer == 0) code_.forget(folder);
                log(answer == 0 ? "setup: the game's code is made again" : "setup: the game's code is kept");
                start_is_good(folder); // counted anew from here
            }
            if (chosen.medium == Medium::usb) outcome = copy_from_usb(model, chosen);
            if (outcome == Outcome::done) outcome = set_up(model, art, chosen);
            if (outcome == Outcome::stopped) return false;
            if (outcome == Outcome::again) {
                news = true;
                continue;
            }
            if (model.stopped()) return false;
            if (!psp::setup::remember_disc(remembered_, chosen.file, chosen.disc) || !remembered_.save(options_.data / "setup.txt")) log("setup: setup.txt could not be written");
            // A disc.txt that names a disc which is not here would cost every start a search.
            if (options_.asked.empty() && !want.empty() && wanted() != chosen.disc) static_cast<void>(remember_disc(options_.data, chosen.disc));
            if (wants_sharp(chosen.disc)) {
                if (sharpen(model, chosen) == Outcome::stopped) return false;
                if (const auto left = wants_sharp(chosen.disc); left && model.sharpening_stopped()) make_behind(chosen.disc, *left, packs_for(found, chosen.disc)); // "Play now"
                if (!remembered_.save(options_.data / "setup.txt")) log("setup: setup.txt could not be written");
            }
            game = game_of(chosen, found);
            log("setup: ready, " + chosen.disc);
            model.finished(options_.tile && options_.tile(game));
            return true;
        }
    } catch (const std::exception &) {
        log("setup: ended by an error of the program");
        static_cast<void>(tell(model, {SetupErrorCode::translate_failed, {}, {}}, {}));
        model.press(SetupButton::cancel);
    }
    return false;
}

} // namespace mhf::ps5
