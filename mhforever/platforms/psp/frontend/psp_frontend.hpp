#pragma once

// Connects a PSP runtime to the desktop host: shows the displayed framebuffer, feeds controller input and plays the
// mixed audio. Used by the game executables and the homebrew runner when a window is wanted.

#include "backdrops.hpp"
#include "mhf/psp/runtime.hpp"
#include "overlay/guide.hpp"
#include "overlay/song_panel.hpp"
#include "screen_display.hpp"
#include "texture_filter.hpp"

// host/keymap.hpp and host/padmap.hpp are not included here on purpose: the PSP runtime and the homebrew runners include this
// header without the SDL host's include directories. The keyboard and controller bindings travel as templates instead.
#include <functional>
#include <cstdint>
#include <memory>
#include <array>
#include <utility>
#include <vector>
#include <optional>
#include <span>
#include <string>

namespace mhf::host {
struct GamepadInfo; // host/host.hpp
struct ActionInfo;  // core/host/actions.hpp, for the same reason only named here
struct ActionBindings;
struct ActionState;
} // namespace mhf::host

namespace mhf::psp {

class Shell;
struct Session;

class Frontend {
public:
    Frontend();
    ~Frontend();

    // The GPU renderer open() uses with `gpu`: "gl" (OpenGL, the default) or "vulkan" (opt-in and experimental until it matches
    // OpenGL, issue #216; the GE's core drawing, see vk_backend.hpp). Before open(). False for any other name. Vulkan
    // falls back to OpenGL where it cannot start, also in a build without it.
    bool set_renderer(const std::string &name);
    // HDR10 on a display that offers it (Vulkan only, off by default): the picture as it is, white at 203 nits, and the flames
    // brighter. Before open(). Without such a display nothing changes.
    void set_hdr(bool on);
    void set_hdr_adjust(); // the menu opens at its HDR page once, when the game is shown in HDR
    void set_hdr_levels(int white, int peak, int effects); // nits; the menu changes them (hdr_color.hpp)

    // Opens the window (hidden = no visible window, for tests). Returns false when no display is available.
    // With `gpu`, the GE draws through OpenGL at `render_scale` times the PSP resolution (software rendering is the
    // fallback when OpenGL 3.3 is missing); with the Vulkan renderer the software renderer's picture is shown
    // through it. `fullscreen` starts in borderless fullscreen; `texture_filter` is the
    // texture filtering mode (Auto, Linear or Nearest) and `target_fps` the output rate: multiples of the game's 30 fps up to 180, made with in-between pictures.
    bool open(const char *title, bool hidden = false, int scale = 2, bool gpu = true, int render_scale = 4,
              bool fullscreen = false, TextureFilter texture_filter = TextureFilter::Auto, int target_fps = 30);

    // The same, with the keyboard and controller bindings the game was given (host::KeyBindings, host::PadBindings). A
    // template, so this header never has to know those types; the frontend instantiates it for the game.
    template <typename KeyBindings, typename PadBindings>
    bool open(const char *title, bool hidden, int scale, bool gpu, int render_scale, bool fullscreen,
              TextureFilter texture_filter, int target_fps, const KeyBindings &keys, const PadBindings &pad) {
        const bool shown = open(title, hidden, scale, gpu, render_scale, fullscreen, texture_filter, target_fps);
        set_bindings(keys, pad);
        return shown;
    }

    // Split screen (Vulkan only, experimental): `players` (1..4) players in one window, each with a game of their own.
    // open_players(1, ...) is open(...) exactly. With 2..4 it opens the window with Vulkan's renderer
    // (set_renderer("vulkan") first) and replaces the first player's session: set up every player after it, through
    // player(k). False (logged) when the window or Vulkan cannot be had; with players > 1 the caller may then play
    // alone (open). Controllers take the seats as they press Cross or Options; the keyboard and the mouse are player 1's.
    bool open_players(int players, const char *title, bool hidden = false, int scale = 2, int render_scale = 4,
                      bool fullscreen = false, TextureFilter texture_filter = TextureFilter::Auto, int target_fps = 30);
    // The same, with the bindings every player starts with (the keyboard's are player 1's).
    template <typename KeyBindings, typename PadBindings>
    bool open_players(int players, const char *title, bool hidden, int scale, int render_scale, bool fullscreen,
                      TextureFilter texture_filter, int target_fps, const KeyBindings &keys, const PadBindings &pad) {
        const bool shown = open_players(players, title, hidden, scale, render_scale, fullscreen, texture_filter, target_fps);
        for (int k = 0; k < this->players(); ++k) player(k).set_bindings(keys, pad);
        return shown;
    }
    // Split screen with players joining and leaving while they play (drop-in, Vulkan only, experimental): up to `most`
    // (2..4) players in one window, run with run_players(start). Player 1 plays in the whole window at first; the
    // layout follows the players who play (1: all of it, 2: one above the other, 3: quadrants with a panel of who plays
    // and who could join, 4: quadrants), and while one or two play a small hint says who could join. A player other than
    // the first leaves through their in-game menu; their seat may be joined again later (a new game). Player 1's game
    // ending ends every game. False (logged) as open_players.
    bool open_drop_in(int most, const char *title, bool hidden = false, int scale = 2, int render_scale = 4,
                      bool fullscreen = false, TextureFilter texture_filter = TextureFilter::Auto, int target_fps = 30);
    template <typename KeyBindings, typename PadBindings>
    bool open_drop_in(int most, const char *title, bool hidden, int scale, int render_scale, bool fullscreen,
                      TextureFilter texture_filter, int target_fps, const KeyBindings &keys, const PadBindings &pad) {
        const bool shown = open_drop_in(most, title, hidden, scale, render_scale, fullscreen, texture_filter, target_fps);
        for (int k = 0; k < this->players(); ++k) player(k).set_bindings(keys, pad);
        return shown;
    }
    // How many players (1 unless open_players opened more; drop-in: the most there may be), and player k's side of the
    // frontend (0: this one): every
    // setting below and attach() are per player.
    [[nodiscard]] int players() const;
    Frontend &player(int k);
    // Runs the players' games: `mains[k]` is player k's main (makes its Runtime, player(k).attach()es it, runs it and
    // returns its result; the runtime must be gone when it returns). One player: mains[0] on this thread, as a game's
    // main would call it. Split screen: each game on a thread of its own while this thread runs the window, the
    // controllers and the sound, until every game ended or the window was closed (which ends them all). Returns the
    // first player's result.
    int run_players(std::vector<std::function<int()>> mains);
    // The same with players joining: player 1's game starts at once, every other player's once a controller joins their
    // seat (Cross or Options); until then their part of the window says what to press, with the name of the controller
    // that would join (its owner's on a console). `start(k, pad)` is player k's main, given the controller that joined
    // (host::GamepadInfo, host/host.hpp: name and profile where the host knows them; player 1: the controller the
    // program was started with, Host::initial_gamepad, or none). One player: start(0, ...) on this thread, as
    // run_players(mains). When every game that started has ended, the players still waiting are let go too.
    // `at_once` (measuring several players without their controllers): every player's game starts at once.
    int run_players(std::function<int(int player, const host::GamepadInfo &pad)> start, bool at_once = false);
    // In player k's main before its runtime is attached (on its thread): the player picks one of `options` in their part
    // of the window with their controller (up and down, Cross). The index picked; -1 without split screen or when the
    // games end first.
    int choose(const std::string &title, const std::vector<std::string> &options);

    // The shell under the players (shell.hpp): tests and debugging.
    [[nodiscard]] Shell &shell() { return *shell_; }

    // Where the bindings changed in the in-game menu are written ("keymap=...\npadmap=...\n"), for the launcher to keep.
    // Empty (the default): changes last for the session.
    void set_controls_file(const std::string &path);
    // Friends in the Online tab (docs/14-rooms-and-friends.md section 4.3): the launcher keeps `friends` current while the
    // game runs; what the player does with them (invite, dismiss an invite) goes to `actions`.
    void set_friends_files(const std::string &friends, const std::string &actions);
    // Without a launcher (the PS5): the in-game menu offers online play itself, a server or Off, in its Online tab even
    // while the game plays offline. The choice is saved with the bindings (server=, room=; set_controls_file).
    void set_online_choice(bool on);
    // A notice over the game, from any thread: a card in the top right corner with a small line, a title, a line under
    // it and a square picture (`icon`: `icon_size` x `icon_size` premultiplied RGBA, R in the low byte; none: a dot).
    // Notices wait their turn and each shows for a few seconds while the game has the input (no menu or system dialog).
    // Only the GPU renderers draw them, as the friends' notices. RetroAchievements' unlocks use it.
    struct OverlayNotice {
        std::string eyebrow, title, detail;
        int icon_size = 0;
        std::vector<std::uint32_t> icon;
        int seconds = 5;
    };
    void post_notice(OverlayNotice notice);
    // A small indicator in the same corner (under the card when one is up): a picture, a short bold text ("3/10") and a
    // name. It stays until set again or hidden (std::nullopt), for a few seconds at most. From any thread.
    struct OverlayIndicator {
        std::string text, name;
        int icon_size = 0;
        std::vector<std::uint32_t> icon;
    };
    void set_indicator(std::optional<OverlayIndicator> indicator);
    // Plays a short sound over the game's own (interleaved stereo 16-bit at 44.1 kHz, the mixer's rate), at the sound
    // effects volume; several can play at once. From any thread. RetroAchievements' unlock chime uses it.
    void play_sound(std::shared_ptr<const std::vector<std::int16_t>> stereo);
    // A texture pack (frontend/texture_pack.hpp): its folder, and the release being played ("ULES01213"), which
    // chooses the pack's ini; `mipmaps` makes mip levels for its images that ship none, and `anisotropy` (1: off, 2, 4,
    // 8 or 16) filters them (gl_backend.hpp, LiveSettings). Before attach(). The Video tab of the in-game menu then
    // turns the pack on and off.
    void set_texture_pack(const std::string &folder, const std::string &game_id, bool mipmaps = false, int anisotropy = 16);
    // Whether the pack is drawn at the start (it is unless said); kept without a pack too, for the one that comes.
    void set_texture_pack_on(bool on);
    // More packs: the menu's switch becomes a choice between none, the first and these, by `names` (the first's too). `used`: the one at
    // the start, 0 for the first. The controls file keeps the name of the last one drawn (option.texturePackUsed=). After set_texture_pack().
    void set_other_texture_packs(std::vector<std::string> folders, std::vector<std::string> names, int used);
    // How many centimetres one unit of the game's 3D world is (LiveSettings), 1 when not said. Before attach().
    void set_world_scale(float centimetres);
    // What a game knows about its textures, for the projected shadows (LiveSettings). Before attach().
    void set_shadow_textures(std::vector<std::uint64_t> air, std::vector<std::uint64_t> solid, std::vector<std::uint64_t> cave);
    void set_shadow_cave_zones(std::vector<std::string> zones);
    void set_shadow_haze_textures(std::vector<std::uint64_t> textures); // the shadows are worked out before these
    void set_shadow_zone_suns(std::vector<std::pair<std::string, std::array<float, 3>>> suns); // zone: height in degrees, darkness (< 0: 0.4), turn in degrees
    void set_shadow_zones(std::vector<std::string> names, std::vector<std::pair<std::uint32_t, int>> textures);
    void set_backdrops(std::vector<std::pair<std::uint64_t, Backdrop>> textures); // pictures that may fill a wider view
    // The quest HUD's size in percent, 50..100 (gl_backend.hpp, LiveSettings). The Video tab of the in-game menu
    // changes it while playing.
    void set_hud(int size);
    // How much of the game's display is drawn (screen_display.hpp), in every player's view: the first player's call counts.
    // Before attach(); offers the Video tab's "Screen display". For a game whose display HudLayout tells (Freedom Unite).
    void set_screen_display(ScreenDisplay display);
    void set_display_signs(std::vector<std::uint64_t> textures); // its signs in the 3D world (LiveSettings::display_signs)
    // Widescreen (gl_backend.hpp, LiveSettings): the 3D fills a window wider than the PSP's screen, 2D keeps its shape.
    // Before attach(); the Video tab turns it on and off while playing.
    void set_widescreen(bool on);
    // SMAA 1x anti-aliasing (gl_backend.hpp, LiveSettings): smooths jagged 3D edges without blurring textures.
    // Before attach(); the Video tab turns it on and off while playing.
    void set_smaa(bool on);
    // A notice shown once a few seconds into the game, for a few seconds (e.g. which button opens the in-game menu on a
    // console, where it is not obvious). An empty title: none, the default.
    void set_start_hint(std::string title, std::string detail);
    // The fps counter in the top right corner (gl_backend.hpp, LiveSettings): the Video tab offers it once this is
    // called, before attach(), and turns it on and off while playing.
    void set_fps_counter(bool on);
    // The shape the game should draw its 3D at (width over height), 0 while widescreen does not apply. Read by the
    // game program's camera hooks.
    [[nodiscard]] float game_aspect() const;
    // The widest shape (width over height) the place the game is at can be shown at: beyond it the scenery ends. 0: no
    // limit of its own. The picture is not stretched further than that; what is left of the view stays black.
    void set_widest(float aspect);
    // The projected shadows as the launcher keeps them (gl_backend.hpp, LiveSettings): on, whole map, quality 0..2,
    // darkness 0..100. The Video tab changes them while playing, and the controls file keeps them for the launcher.
    // The game's fires (LiveSettings::fire): softer light and finer flames, or as the game draws them.
    void set_fire(bool enhanced);
    void set_shadows(bool on, bool whole_map, int quality, int darkness, bool ambient_occlusion = true);
    // Turns the hunting horn's songs on (an enhancement, off unless called) at the place the player chose; the in-game menu
    // changes the place or lets the player drag them anywhere, and the controls file keeps the new
    // spot for the launcher.
    void set_song_spot(overlay::SongSpot spot);
    // The songs can be shown at all (the game maps them): the in-game menu then turns them on and off, and the controls file
    // keeps the choice (`horn-songs`). Without a call, set_song_spot turns them on with no switch.
    void offer_songs(bool on, overlay::SongSpot spot);

    // An option of the game the in-game menu changes while playing (an enhancement whose hook reads it every time). The
    // controls file keeps its value for the launcher as "option.<setting>=true|false" (a switch) or "=<number>" (a
    // slider, or the place of a choice), where <setting> is the launcher's name for it.
    struct GameOption {
        std::string setting; // "fastSupplyBox"
        std::string label, detail;
        bool slider = false; // a switch (value 0 or 1) or a slider (min..max by step, in percent)
        int value = 0, min = 0, max = 1, step = 1;
        std::string shown_with; // the setting of a switch that must be on for this row to show ("analogCamera")
        std::function<void(int)> changed; // runs on the game's thread when the player changes it
        // A choice instead of a switch or slider: `value` is one of these values, shown by its name. Named choices keep
        // the same stored values even if their display order changes.
        struct Choice { int value; std::string label; };
        std::vector<Choice> choices{};
        int choice_index() const {
            for (std::size_t i = 0; i < choices.size(); ++i)
                if (choices[i].value == value) return static_cast<int>(i);
            return 0;
        }
        int choice_value(int index) const {
            const auto i = static_cast<std::size_t>(index);
            return i < choices.size() ? choices[i].value : value;
        }
        bool opengl_only = false;         // upstream's Vulkan renderer does not draw it yet; ours draws everything OpenGL's does, so it is not used
        std::string section{};            // the part of the menu's Enhancements it is in, as in the launcher: "Hunting"
        std::string unit = "%";           // after a slider's number
        int decimals = 0;                 // how many of that number's digits go after its point
        // An option of a mod (docs/23-mods.md): it has the Mods tab, and only what the player changes there is saved, as
        // "mod-option.<name>=<value><tab><mod>".
        std::string mod{}, mod_option{};
        bool touched = false;
    };
    void add_game_option(GameOption option);
    // Looks to choose from as a whole (an enhancement, for a console whose power is known): the Video tab starts with a
    // "Graphics preset" row that sets everything a preset says, and shows "Custom" while the settings are none of them. The first
    // one's resolution is the recommended one. With presets the controls file also keeps the resolution, the frame rate and
    // the texture pack's switch (option.scale=, option.fps=, option.texturePack=). `scale`: the resolution asked for at the
    // start. Before attach(). Without a call nothing changes.
    struct GraphicsPreset {
        std::string name, detail;
        int scale = 4, fps = 30;
        bool widescreen = false, smaa = false, fire = false; // `fire`: the finer ones
        bool texture_pack = false;                           // with its mipmaps and full anisotropic filtering
        bool shadows = false;                                // what follows counts only with them
        bool whole_map = true, ambient_occlusion = true;
        int shadow_quality = 2, shadow_darkness = 50;
        std::vector<std::pair<std::string, int>> game_options{}; // GameOption::setting and its value
    };
    void offer_graphics_presets(std::vector<GraphicsPreset> presets, int scale);
    void add_enhancement(std::string section, GameOption option);
    // The Gathering Hall's chat over the ad hoc server (docs/08-multiplayer.md): the T key, or the Online tab, writes a
    // message; what the others write shows in the corner. Called again to turn it on and off while playing.
    void offer_hall_chat(bool on);
    // The hunting horn's songs (overlay/song_panel.hpp), from the `extra` poll: shown at their place while the game draws
    // its quest HUD and no menu, system dialog or notice is up; std::nullopt (no horn, not in a quest) hides them. Only
    // the GPU renderers find the quest HUD, so the software renderer never shows them.
    void set_song_panel(std::optional<overlay::SongPanel> panel);
    // The game's handbook (overlay/guide.hpp): its pages once, then from the `extra` poll the page of what the player holds
    // and the game's own rows for it. The menu shows a Guide section while there are pages.
    void set_guide(std::vector<overlay::GuidePage> pages);
    void set_guide_now(overlay::GuideNow now);
    // A short game-provided action prompt; hidden with the quest HUD and while menus are open.
    void set_game_hint(std::string hint, std::vector<overlay::HintSprite> sprites = {});
    // The sharpness gauge, from the `extra` poll: how much of the current colour is left (0..1). The GPU renderers
    // darken the worn part of the blade the game draws (LiveSettings::sharpness_left); std::nullopt leaves it as drawn.
    void set_sharpness(std::optional<float> left);
    // The large monsters' health at the top middle of the quest HUD (overlay/song_panel.hpp, MonsterHealthPanel), from the
    // `extra` poll: shown with the quest HUD as the songs are; std::nullopt hides it.
    void set_monster_health(std::optional<overlay::MonsterHealthPanel> panel);
    // The motors of this player's controller (Host::rumble), from the `extra` poll.
    void rumble(float low, float high, int ms);
    // The colour of its light (Host::light), from the `extra` poll too.
    void light(int rgb);
    [[nodiscard]] bool game_input_blocked() const;
    // Mouse look: while `wanted` says so and the game has the input (no menu, system dialog or song placing), the mouse
    // is held in the window and its motion reaches the game's hooks (ControllerState::mouse_x and mouse_y). Asked on the
    // game's thread at every poll.
    void set_mouse_look(std::function<bool()> wanted);
    // Advanced controls (core/host/actions.hpp): the game's id in the launcher (game_actions.hpp), the player's bindings
    // and the situation the game is in, asked on its thread at every poll. The menu's Controls tab changes them. No
    // bindings: the simple ones alone.
    void set_actions(std::string_view game, const std::vector<host::ActionBindings> &bindings,
                     std::function<host::ActionState()> state);

    // Installs the runtime's host hook. `extra` runs on every poll too (frame dumps, time limits...).
    void attach(Runtime &rt, std::function<void()> extra = {});

private:
    // Which physical key and which controller button stand for which pad button; defined in the frontend, which does know
    // host::KeyBindings and host::PadBindings.
    template <typename KeyBindings, typename PadBindings>
    void set_bindings(const KeyBindings &keys, const PadBindings &pad);

    // The player's session (session.hpp); the shell (shell.hpp) holds it with the host and Vulkan's window.
    Session &session() const;

    // Another player's side (player()): the shell is the first player's.
    Frontend(Shell &shell, int index);

    std::unique_ptr<Shell> owned_; // the first player's Frontend owns the shell
    Shell *shell_;
    int index_ = 0;
    std::vector<std::unique_ptr<Frontend>> others_; // player(1..)
};

} // namespace mhf::psp
