#include "hdr_color.hpp"
#include "psp_frontend.hpp"

#include "texture_making.hpp"
#include "host/game_actions.hpp"
#include "host/keymap.hpp"
#include "host/padmap.hpp"
#include "session.hpp"
#include "shell.hpp"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <utility>

namespace mhf::psp {

Frontend::Frontend() : owned_(std::make_unique<Shell>()), shell_(owned_.get()) {}
Frontend::Frontend(Shell &shell, int index) : shell_(&shell), index_(index) {}
Frontend::~Frontend() = default;

Session &Frontend::session() const { return shell_->session(static_cast<std::size_t>(index_)); }

bool Frontend::set_renderer(const std::string &name) { return shell_->set_renderer(name); }
void Frontend::set_hdr(bool on) {
    shell_->set_hdr(on);
    hdr::display.wanted = on;
}
void Frontend::set_hdr_adjust() { hdr::display.adjusted = false; }
void Frontend::set_hdr_levels(int white, int peak, int effects) {
    hdr::set_levels(static_cast<float>(white), static_cast<float>(peak), static_cast<float>(effects));
}

bool Frontend::open(const char *title, bool hidden, int scale, bool gpu, int render_scale, bool fullscreen,
                    TextureFilter texture_filter, int target_fps) {
    return shell_->open(title, hidden, scale, gpu, render_scale, fullscreen, texture_filter, target_fps);
}

bool Frontend::open_players(int players, const char *title, bool hidden, int scale, int render_scale, bool fullscreen,
                            TextureFilter texture_filter, int target_fps) {
    if (players == 1) return open(title, hidden, scale, true, render_scale, fullscreen, texture_filter, target_fps);
    others_.clear();
    if (index_ != 0 || !shell_->open_split(players, title, hidden, scale, render_scale, fullscreen, texture_filter, target_fps)) {
        return false;
    }
    for (int k = 1; k < players; ++k) others_.push_back(std::unique_ptr<Frontend>(new Frontend(*shell_, k)));
    return true;
}

bool Frontend::open_drop_in(int most, const char *title, bool hidden, int scale, int render_scale, bool fullscreen,
                            TextureFilter texture_filter, int target_fps) {
    others_.clear();
    if (index_ != 0 ||
        !shell_->open_split(most, title, hidden, scale, render_scale, fullscreen, texture_filter, target_fps, true)) {
        return false;
    }
    for (int k = 1; k < most; ++k) others_.push_back(std::unique_ptr<Frontend>(new Frontend(*shell_, k)));
    return true;
}

int Frontend::players() const { return index_ == 0 ? static_cast<int>(others_.size()) + 1 : 1; }

Frontend &Frontend::player(int k) {
    if (k <= 0 || index_ != 0 || k > static_cast<int>(others_.size())) return *this;
    return *others_[static_cast<std::size_t>(k - 1)];
}

int Frontend::run_players(std::vector<std::function<int()>> mains) { return shell_->run(std::move(mains)); }

int Frontend::run_players(std::function<int(int player, const host::GamepadInfo &pad)> start, bool at_once) {
    return shell_->run(std::move(start), at_once);
}

int Frontend::choose(const std::string &title, const std::vector<std::string> &options) {
    return shell_->choose(index_, title, options);
}

void Frontend::set_controls_file(const std::string &path) { session().controls_file = std::filesystem::path(path); }

void Frontend::set_texture_pack(const std::string &folder, const std::string &game_id, bool mipmaps, int anisotropy) {
    Session &s = session();
    s.live.texture_pack_folder = folder;
    s.live.texture_pack_game = game_id;
    s.live.texture_pack_mipmaps = mipmaps;
    s.live.texture_pack_anisotropy = std::clamp(anisotropy, 1, 16);
}

void Frontend::set_texture_pack_on(bool on) { session().live.texture_pack = on; }

void Frontend::set_other_texture_packs(std::vector<std::string> folders, std::vector<std::string> names, int used) {
    LiveSettings &live = session().live;
    folders.resize(std::min(folders.size(), textures::kMostPacks - 1));
    while (names.size() < folders.size() + 1) names.push_back("Pack " + std::to_string(names.size() + 1));
    live.texture_pack_used = std::clamp(used, 0, static_cast<int>(folders.size()));
    live.other_texture_packs = std::move(folders);
    live.texture_pack_names = std::move(names);
}

void Frontend::set_world_scale(float centimetres) { session().live.world_scale = centimetres; }

void Frontend::set_shadow_textures(std::vector<std::uint64_t> air, std::vector<std::uint64_t> solid, std::vector<std::uint64_t> cave) {
    Session &s = session();
    s.live.shadow_air_textures = std::move(air);
    s.live.shadow_solid_textures = std::move(solid);
    s.live.shadow_cave_textures = std::move(cave);
}

void Frontend::set_shadow_haze_textures(std::vector<std::uint64_t> textures) { session().live.shadow_haze_textures = std::move(textures); }
void Frontend::set_shadow_zone_suns(std::vector<std::pair<std::string, std::array<float, 3>>> suns) { session().live.shadow_zone_suns = std::move(suns); }
void Frontend::set_shadow_cave_zones(std::vector<std::string> zones) { session().live.shadow_cave_zones = std::move(zones); }

void Frontend::set_shadow_zones(std::vector<std::string> names, std::vector<std::pair<std::uint32_t, int>> textures) {
    Session &s = session();
    s.live.shadow_zone_names = std::move(names);
    s.live.shadow_zone_textures = std::move(textures);
}

void Frontend::set_backdrops(std::vector<std::pair<std::uint64_t, Backdrop>> textures) {
    const char *on = std::getenv("MHF_WIDE_BACKDROPS");
    if (on == nullptr || on[0] != '0') session().live.backdrops = std::move(textures);
}

void Frontend::set_hud(int size) { session().live.hud_size = std::clamp(size, 50, 100); }

void Frontend::set_screen_display(ScreenDisplay display) {
    Session &s = session();
    if (index_ == 0) s.live.screen_display->store(display);
    s.screen_display_offered = true;
}

void Frontend::set_display_signs(std::vector<std::uint64_t> textures) { session().live.display_signs = std::move(textures); }

void Frontend::set_widescreen(bool on) {
    Session &s = session();
    s.live.widescreen = on;
    s.widescreen_known = true;
    s.widescreen_offered = true;
}

void Frontend::set_smaa(bool on) {
    Session &s = session();
    s.live.smaa = on;
    s.smaa_known = true;
}

void Frontend::set_fps_counter(bool on) {
    Session &s = session();
    s.live.fps_counter = on;
    s.fps_counter_offered = true;
}

void Frontend::set_start_hint(std::string title, std::string detail) {
    Session &s = session();
    s.start_hint.title = std::move(title);
    s.start_hint.detail = std::move(detail);
}

void Frontend::set_widest(float aspect) { session().live.widest.store(aspect, std::memory_order_relaxed); }
float Frontend::game_aspect() const { return session().live.wide_aspect.load(std::memory_order_relaxed); }

void Frontend::set_shadows(bool on, bool whole_map, int quality, int darkness, bool ambient_occlusion) {
    Session &s = session();
    s.live.shadow = on;
    s.live.ambient_occlusion = ambient_occlusion;
    s.live.shadow_whole_map = whole_map;
    s.live.shadow_quality = std::clamp(quality, 0, 2);
    s.live.shadow_strength = static_cast<float>(std::clamp(darkness, 0, 100)) / 100.0f;
    s.shadows_known = true;
    s.shadows_offered = true;
}

void Frontend::set_fire(bool enhanced) { session().live.fire = enhanced; }

void Frontend::set_song_spot(overlay::SongSpot spot) { session().song_spot = spot; }

void Frontend::offer_songs(bool on, overlay::SongSpot spot) {
    Session &s = session();
    s.song_spot = spot;
    s.songs_offered = true;
    s.songs_on = on;
}

void Frontend::add_game_option(GameOption option) { session().game_options.push_back(std::move(option)); }

void Frontend::offer_graphics_presets(std::vector<GraphicsPreset> presets, int scale) {
    Session &s = session();
    s.graphics_presets = std::move(presets);
    s.chosen_scale = scale;
    s.live.scale_most = scale;
}

void Frontend::add_enhancement(std::string section, GameOption option) {
    option.section = std::move(section);
    add_game_option(std::move(option));
}

void Frontend::offer_hall_chat(bool on) {
    Session &s = session();
    s.chat_offered = true;
    s.chat_on = on;
}

void Frontend::set_mouse_look(std::function<bool()> wanted) { session().mouse_look = std::move(wanted); }

void Frontend::set_actions(std::string_view game, const std::vector<host::ActionBindings> &bindings,
                           std::function<host::ActionState()> state) {
    Session &s = session();
    if (index_ != 0) return; // the keyboard, the mouse and the actions are the first player's
    s.game_id = game;
    s.actions.set(s.io, host::game_actions(game), bindings, std::move(state));
    s.action_bindings = bindings;
}

void Frontend::rumble(float low, float high, int ms) { session().io.rumble(low, high, ms); }

void Frontend::light(int rgb) { session().io.light(rgb); }

bool Frontend::game_input_blocked() const {
    Session &s = session();
    return s.menu_open || s.song_placing || s.dialog_input || s.chat.writing() || s.game_hint_input_latched;
}

void Frontend::set_game_hint(std::string hint, std::vector<overlay::HintSprite> sprites) {
    Session &s = session();
    s.game_hint = std::move(hint);
    s.game_hint_sprites = std::move(sprites);
}

void Frontend::set_sharpness(std::optional<float> left) {
    session().live.sharpness_left.store(left ? std::clamp(*left, 0.0f, 1.0f) : -1.0f, std::memory_order_relaxed);
}

void Frontend::set_monster_health(std::optional<overlay::MonsterHealthPanel> panel) {
    session().monster_health = std::move(panel);
}

void Frontend::set_song_panel(std::optional<overlay::SongPanel> panel) {
    Session &s = session();
    if (panel) s.songs_seen = panel;
    s.songs = std::move(panel);
}

void Frontend::set_guide(std::vector<overlay::GuidePage> pages) { session().guide = std::move(pages); }

void Frontend::set_guide_now(overlay::GuideNow now) { session().guide_now = std::move(now); }

void Frontend::set_online_choice(bool on) { session().online_choice = on; }

void Frontend::set_friends_files(const std::string &friends, const std::string &actions) {
    Session &s = session();
    s.friends_file = std::filesystem::path(friends);
    s.friend_actions_file = std::filesystem::path(actions);
}

void Frontend::post_notice(OverlayNotice notice) {
    Session &s = session();
    Session::Notice n;
    n.eyebrow = std::move(notice.eyebrow);
    n.title = std::move(notice.title);
    n.detail = std::move(notice.detail);
    if (notice.icon_size > 0 && notice.icon.size() == static_cast<std::size_t>(notice.icon_size) * static_cast<std::size_t>(notice.icon_size)) {
        n.icon_size = notice.icon_size;
        n.icon = std::move(notice.icon);
    }
    n.seconds = std::clamp(notice.seconds, 1, 30);
    if (n.title.empty()) return;
    std::lock_guard lock(s.dialog_mutex);
    if (s.notice_queue.size() < 16) s.notice_queue.push_back(std::move(n)); // a flood keeps the first ones
}

void Frontend::play_sound(std::shared_ptr<const std::vector<std::int16_t>> stereo) {
    if (!stereo || stereo->empty()) return;
    Session &s = session();
    std::lock_guard lock(s.sounds_mutex);
    if (s.sounds.size() >= 4) s.sounds.erase(s.sounds.begin()); // a burst keeps the newest
    s.sounds.push_back({std::move(stereo), 0});
    s.any_sound = true;
}

void Frontend::set_indicator(std::optional<OverlayIndicator> indicator) {
    Session &s = session();
    std::optional<Session::Indicator> next;
    if (indicator) {
        next = Session::Indicator{};
        next->text = std::move(indicator->text);
        next->name = std::move(indicator->name);
        if (indicator->icon_size > 0 &&
            indicator->icon.size() == static_cast<std::size_t>(indicator->icon_size) * static_cast<std::size_t>(indicator->icon_size)) {
            next->icon_size = indicator->icon_size;
            next->icon = std::move(indicator->icon);
        }
    }
    std::lock_guard lock(s.dialog_mutex);
    s.indicator_posted = std::move(next); // only the latest counts
}

template <typename KeyBindings, typename PadBindings>
void Frontend::set_bindings(const KeyBindings &keys, const PadBindings &pad) {
    Session &s = session();
    s.keys = keys;
    s.pad = pad;
    s.io.set_keymap(keys);
    s.io.set_padmap(pad);
}

// The game's keyboard and controller bindings (mhfu --keymap, --padmap); the homebrew runner never instantiates it.
template void Frontend::set_bindings<host::KeyBindings, host::PadBindings>(const host::KeyBindings &, const host::PadBindings &);

void Frontend::attach(Runtime &rt, std::function<void()> extra) { session().attach(rt, std::move(extra)); }

} // namespace mhf::psp
