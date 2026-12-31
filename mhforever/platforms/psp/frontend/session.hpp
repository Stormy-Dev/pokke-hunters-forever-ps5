#pragma once

// One player's side of the frontend: the runtime's host hook (input, the in-game menu, the system dialogs and the
// overlays drawn over the game, the sound), what the in-game menu changes while the game runs (LiveSettings), and the
// player's bindings and controls file. It reaches the host only through its SessionIO (session_io.hpp); what all
// players share, the host and Vulkan's device and window, is the Shell's (shell.hpp).

#include "texture_making.hpp"
#include "dialog_overlay.hpp"
#include "frame_pacing_report.hpp"
#include "gl_backend.hpp"
#include "hall_chat.hpp"
#include "host/action_menu.hpp"
#include "host/action_player.hpp"
#include "host/keymap.hpp"
#include "host/padmap.hpp"
#include "overlay/guide.hpp"
#include "overlay/menu.hpp"
#include "psp_frontend.hpp"
#include "session_io.hpp"

#include "mhf/psp/dialog.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace mhf::psp {

namespace vk {
class Context;
class PictureTarget;
} // namespace vk

// Where a session's GPU renderer draws: OpenGL in the host's window, or Vulkan with the shell's device into the window
// (its vk::Presenter) or, in split screen, into a picture of its own (a vk::ViewTarget).
struct SessionTarget {
    void *gl_window = nullptr; // the SDL_Window that holds OpenGL's context
    vk::Context *vk_context = nullptr;
    vk::PictureTarget *vk_target = nullptr;
};

// The menu's keys from a gamepad: presses, with the repeat of a held direction.
struct MenuPad {
    bool up{}, down{}, left{}, right{}, accept{}, back{}, prev{}, next{};
    std::uint64_t repeat_at_ms[4]{};
};

struct Session {
    explicit Session(SessionIO &io);
    ~Session();
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    // Installs the runtime's host hook (Frontend::attach). `extra` runs on every poll too.
    void attach(Runtime &rt, std::function<void()> extra);

    SessionIO &io; // the host, as this player sees it
    // Where the GPU renderer draws (from Shell::open, with open, gpu and vulkan below).
    SessionTarget target;
    std::vector<std::uint32_t> frame = std::vector<std::uint32_t>(480 * 272);
    std::uint64_t last_vblank{};
    std::uint64_t last_audio_us{};
    double audio_owed{};        // frames of real time not yet handed to the device (keeps the fraction of a frame)
    bool audio_primed{};
    // MHF_AUDIO_LOG=1: how well the output device is fed (why the sound may click), printed every 5 s.
    struct AudioStats {
        std::uint64_t polls{}, empty{}, lost_us{}, longest_gap_us{}, dropped{}, min_queued{~0ull}, sum_queued{};
        std::uint64_t last_print_us{};
    } audio_stats;
    // The in-game menu (docs/07-launcher-ux.md section 3c): Escape (or the guide button) opens it over the running game.
    overlay::Menu menu;
    std::unique_ptr<overlay::MenuRenderer> menu_renderer; // worker thread (GL path) or the emulation thread (software)
    std::optional<overlay::MenuView> menu_pending;        // for the worker (guarded by dialog_mutex)
    int overlay_pixel_w{1920}, overlay_pixel_h{1088};    // the size the menu and the dialogs are shown at (dialog_mutex)
    std::atomic<bool> menu_open{false};
    bool menu_confirming_quit{};
    int menu_asking_textures{}; // for this pack, counted from 1 (0: not asking): when to make the textures that are not there yet (texture_making.hpp)
    // By the pack's place:
    std::array<bool, textures::kMostPacks> textures_awaited{}; // they were not there at the last look: once they are, they are used
    std::array<int, textures::kMostPacks> textures_shown{};    // how far the menu said they are, and one more; 0: not looked yet
    std::chrono::steady_clock::time_point hdr_page_due{}; // show_hdr_page
    std::unique_ptr<overlay::MenuRenderer> menu_layouter; // the mouse needs to know where everything is drawn
    bool menu_requested{};
    bool guide_down{};
    // The open menu between polls (step_menu).
    std::chrono::steady_clock::time_point menu_started;
    overlay::MenuLayout menu_layout;
    std::uint64_t menu_layout_version{~0ull}, menu_shown_version{~0ull};
    bool menu_fullscreen = false; // the window, as the menu shows it: Alt+Enter and a slow window manager change it too
    int menu_dragging{-1}, menu_pointer_row{-1};
    // A finger on the menu: it acts when lifted where it landed, and scrolls the rows when it moves up or down first.
    struct MenuFinger {
        bool down{}, scrolling{};
        float y{}; // menu canvas units (272 high): where it landed, then where it last was
        overlay::MenuLayout::Hit hit;
        float speed{}; // units a second: the rows go on at it when the finger leaves, and slow down
        std::chrono::steady_clock::time_point at; // when `y` and `speed` were last brought up to date
    } menu_finger;
    MenuPad menu_pad;
    std::vector<std::uint32_t> soft_menu; // software path: the menu's picture, 480x272
    int music_volume{100}, sfx_volume{100};
    // play_sound(): the sounds playing over the game's own, and how far each is (sounds_mutex).
    struct HostSound {
        std::shared_ptr<const std::vector<std::int16_t>> samples;
        std::size_t at = 0; // in samples (two per frame)
    };
    std::mutex sounds_mutex;
    std::vector<HostSound> sounds;
    std::atomic<bool> any_sound{false};
    host::KeyBindings keys; // what the Controls tab edits; the host reads them on every poll
    host::PadBindings pad;
    int capture_id{};       // the Controls row waiting for a key or a button, 0 when none
    bool capture_guide_down{}; // the guide button was down at the last poll of a capture (it cancels when pressed)
    std::filesystem::path controls_file; // where a change is written for the launcher (empty: not at all)
    // Friends in the Online tab, as the launcher writes them (friends_file) and what the player does with them
    // (friend_actions_file); empty: no friends shown.
    struct Friend {
        bool invite{};       // an invite from this friend, else the friend and where they are
        std::string key, name, state, server, room;
    };
    std::filesystem::path friends_file, friend_actions_file;
    std::vector<Friend> friends;
    bool friends_expanded{}; // the Online tab shows every friend online, not five
    // The hall the game is in (Runtime::adhoc_hall), looked at once a second while the menu is open, and the player's name.
    Runtime::AdhocHall hall;
    std::string nickname;
    std::chrono::steady_clock::time_point hall_looked{};
    std::filesystem::file_time_type friends_time{};
    std::chrono::steady_clock::time_point friends_looked{};
    // The Online tab (docs/14-rooms-and-friends.md section 3.4): the private room, read from the runtime when the menu
    // opens. `last_room` brings a code back when the player returns to private halls.
    bool online{}, room_known{};
    bool pauses = true; // the menu holds the game's thread (session.cpp, pause_behind_menu); a test that polls by hand turns it off
    bool net_up{}; // online, and the game's ad hoc network was up when the menu opened: it is not paused
    // A frontend without a launcher (the PS5): the Online tab is there offline too, and its server list starts with
    // "Off"; the choice is written to controls_file (server=) for the next start (Frontend::set_online_choice).
    bool online_choice{};
    bool split_network{}; // this game meets the other players of split screen on their own network: a server applies next start
    std::string room, last_room, room_note, server;
    // Whose room is whose, as far as this session knows: the codes the player made are theirs on any server (nobody
    // else has them); a friend's room is theirs only on the server it was joined on (room_key), as elsewhere the same
    // code is another room, without them.
    std::set<std::string> own_rooms;
    std::map<std::string, std::string> friend_rooms;
    // Joining a friend's room: the code as typed (keyboard) or picked (the code keyboard, for controllers).
    std::string code_typed;
    bool code_typing{}, code_keyboard{}; // the keyboard types into the code field; the on-screen one is up (controller)
    bool menu_pad_used{}; // the last key came from a controller: its hints, and the code keyboard for typing
    std::string title;
    LiveSettings live; // what the menu changes while the game runs
    std::string capture_settings, capture_copy_note;
    bool capture_copied_csv = false; // the note is about the diagnostics, not the results
    std::uint64_t last_poll_us = 0;
    // Debugging: MHF_PACING_CAPTURE=<seconds> measures the frame pacing that long after the first poll and logs it.
    double auto_capture_after{-1.0};
    std::uint64_t first_poll_us{};
    bool auto_capture_started{}, auto_capture_done{};
    std::optional<FramePacingReport> last_capture, previous_capture;
    bool capture_too_short{};
    bool open{};
    bool gpu{};
    bool vulkan{}; // the GPU renderer is Vulkan's (set_renderer), not OpenGL's
    int render_scale{4};
    TextureFilter texture_filter{TextureFilter::Auto};
    bool texture_filter_changed{}; // the player changed Texture filtering in the in-game menu: write it back to the launcher
    int target_fps{30};
    std::atomic<int> gpu_state{0};
    // System dialogs drawn over the game. Drawing one takes a few tens of milliseconds at 4x, so a worker thread
    // does it; the emulation thread only hands over the latest view.
    std::unique_ptr<DialogOverlay> dialogs;
    OverlayImage overlay;                    // GPU renderers (GE thread reads it)
    std::mutex soft_mutex;
    std::vector<std::uint32_t> soft_overlay; // software path, 480x272
    std::vector<DialogOverlay::Target> dialog_targets; // what can be clicked in the dialog shown (dialog_mutex)
    std::atomic<bool> dialog_clicks{};                 // a dialog takes the mouse (read by Android's touch controls)
    std::uint64_t dialog_version{~0ull};
    bool dialog_visible{};
    bool dialog_input{}; // the dialog shown takes the player's input (a toast or the chat's messages do not)
    // The hall's chat (offer_hall_chat): the T key or the Online tab opens it; its messages share the dialogs' picture.
    HallChat chat;
    bool chat_offered{}, chat_on{};
    bool chat_came{};                // a message came in this poll: the open menu shows it
    bool chat_requested{};           // the Online tab's button: write once the menu is closed
    std::uint32_t chat_held{};       // buttons still down from writing: the game does not get them until released
    std::thread dialog_thread;
    std::mutex dialog_mutex;
    std::condition_variable dialog_cv;
    std::optional<DialogView> dialog_pending;
    // The top right corner over the game, drawn by the worker: a card (friends who came into the player's room or left
    // it, RetroAchievements, what the shell tells) and a small indicator under it (an achievement's progress), either one
    // or both; nothing takes it down. Shown while no menu or system dialog is up.
    struct Indicator {
        std::string text, name;
        int icon_size = 0;
        std::vector<std::uint32_t> icon;
    };
    struct Notice {
        std::string title, detail;
        std::string eyebrow;             // with an eyebrow or a picture: the taller card (render_badge_notice)
        int icon_size = 0;
        std::vector<std::uint32_t> icon;
        int seconds = 5;
        std::optional<Indicator> indicator; // what the worker draws under the card
        bool status = false;                // the shell's (show_status): gives way to the others
    };
    std::optional<Notice> notice_pending;
    std::deque<Notice> notice_queue; // post_notice(): cards waiting their turn (dialog_mutex)
    // set_indicator(): the latest indicator asked for, not shown yet (dialog_mutex)
    std::optional<std::optional<Indicator>> indicator_posted;
    // On the game's thread: what the corner shows.
    std::optional<Notice> card;               // its title is never empty
    std::chrono::steady_clock::time_point notice_until{};
    std::optional<Indicator> indicator;
    std::chrono::steady_clock::time_point indicator_until{}, indicator_drawn{};
    bool corner_dirty{};                      // the corner changed: draw it again
    bool notice_shown{};                      // the corner holds the overlay (a card or an indicator)
    std::vector<std::string> in_my_room; // the keys of the friends playing in the player's room, last time looked
    // What the shell tells the player (SessionIO::status, split screen), shown as a notice while it lasts.
    std::string status_shown;
    // set_start_hint: shown once, a few seconds after the game's pictures first came; when the time came.
    Notice start_hint;
    std::chrono::steady_clock::time_point start_hint_at{};
    bool start_hint_done{};
    std::chrono::steady_clock::time_point status_posted{};
    // The hunting horn's songs (set_song_panel), drawn by the worker at the player's place while the quest HUD is up.
    // Only the newest matters: `songs` from the host, `songs_shown` what the worker was last asked to show (std::nullopt:
    // nothing), `songs_pending` the worker's next job (an empty view takes them down).
    struct SongsView {
        overlay::SongPanel panel;
        overlay::SongSpot spot;
        int hud_size{}, width{}, height{};
        bool placing{};
        float aspect{}; // widescreen: the stretched picture's shape (0: the PSP's)
        bool operator==(const SongsView &) const = default;
    };
    std::optional<overlay::SongSpot> song_spot; // where the player wants them (std::nullopt: the songs are off)
    bool songs_offered{}; // offer_songs: the in-game menu turns them on and off
    bool songs_on{true};  // and they are on
    std::vector<Frontend::GameOption> game_options; // add_game_option: the game's options, and the mods' (add_mod_options)
    bool mod_options_added = false;
    std::vector<Frontend::GraphicsPreset> graphics_presets; // offer_graphics_presets (empty: not offered)
    int chosen_scale{4}; // with them: the resolution the player chose. render_scale is the one drawn at (split screen, little memory)
    std::function<bool()> mouse_look;               // set_mouse_look
    host::ActionPlayer actions;                     // set_actions
    host::ActionMenu action_menu;                   // and their rows in the Controls tab, set when the menu first opens
    bool action_menu_set{};
    std::string game_id;                            // the game's id in the launcher (set_actions)
    std::vector<host::ActionBindings> action_bindings;
    bool hud_size_changed{}; // the Video tab changed the HUD's size: the controls file keeps it
    bool screen_display_offered{}; // set_screen_display: the Video tab changes it, and the controls file keeps what lasts
    bool widescreen_known{}; // widescreen came from the launcher or the Video tab changed it: the controls file keeps it
    bool smaa_known{}; // SMAA came from the launcher or the Video tab changed it: the controls file keeps it
    bool fps_counter_offered{}; // set_fps_counter: the Video tab turns it on and off, and the controls file keeps it
    bool pack_filter_changed{}; // the Video tab changed the texture pack's mipmaps or anisotropic filtering: kept too
    bool shadows_known{}; // the shadows' settings came from the launcher or the Video tab changed them: the controls file keeps them
    // The game supports them (it called set_widescreen / set_shadows: camera hooks, zones): only then does the Video tab
    // offer them. A game without them (Freedom) would get a stretched picture, or shadows that cost and show nothing.
    bool widescreen_offered{}, shadows_offered{};
    bool game_hint_input_latched = false;
    std::string game_hint;
    std::vector<overlay::HintSprite> game_hint_sprites;
    std::optional<overlay::MonsterHealthPanel> monster_health; // set_monster_health
    std::optional<overlay::SongPanel> songs;
    std::optional<overlay::SongPanel> songs_seen; // the last songs the host gave, for moving them from the menu
    // The Guide section (Frontend::set_guide): its pages, what the game says now, and the page open: kGuideList the list,
    // kGuideHeld the page of what the player holds (the list when nothing fits), set each time the menu opens.
    static constexpr int kGuideList = -1, kGuideHeld = -2;
    std::vector<overlay::GuidePage> guide;
    overlay::GuideNow guide_now;
    int guide_page{kGuideHeld};
    // Moving the songs (the in-game menu's "Move the songs anywhere"): where the card's top left corner is now, and the mouse's
    // grip on it while a button is held.
    bool song_placing{}, song_placing_requested{};
    float song_x{}, song_y{}, song_grip_x{}, song_grip_y{};
    bool song_dragging{};
    MenuPad song_pad;
    std::chrono::steady_clock::time_point song_placing_started;
    std::optional<SongsView> songs_shown;
    std::optional<std::optional<SongsView>> songs_pending; // dialog_mutex
    std::chrono::steady_clock::time_point quest_hud_seen{};
    // Whose picture the overlay holds (written with overlay.mutex held): the songs give way to everything else and only
    // ever take down their own picture.
    enum class OverlayOwner { none, menu, dialog, notice, songs };
    std::atomic<OverlayOwner> overlay_owner{OverlayOwner::none};
    bool dialog_stop{};
    std::filesystem::path font_directory;

    void dialog_worker();
    Runtime *runtime{}; // 0 not started, 1 active, 2 unavailable (software presentation)
};

} // namespace mhf::psp
