#include "shell.hpp"

#if defined(MHF_HAS_VULKAN)
#include "vk_compositor.hpp"
#include "vk_context.hpp"
#include "vk_present.hpp"
#include "vk_view.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <ctime>
#include <mutex>
#include <optional>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace mhf::psp {

bool Shell::set_renderer(const std::string &name) {
    if (name == "gl" || name == "opengl") {
        vulkan_ = false;
        return true;
    }
    if (name == "vulkan") {
#if defined(MHF_HAS_VULKAN)
        vulkan_ = true;
#else
        std::fprintf(stderr, "[frontend] this build has no Vulkan renderer: using OpenGL\n");
        vulkan_ = false;
#endif
        return true;
    }
    return false;
}

void DirectIO::present(const std::uint32_t *pixels, int width, int height, int stride) {
#if defined(MHF_HAS_VULKAN)
    if (presenter_ != nullptr) {
        if (!presenter_->show(pixels, width, height, stride) && !vk_failed_logged_) {
            vk_failed_logged_ = true;
            std::fprintf(stderr, "[frontend] the Vulkan device was lost: nothing more is shown\n");
        }
        return;
    }
#endif
    host_.present(pixels, width, height, stride);
}

#if defined(MHF_HAS_VULKAN)
// Vulkan's device and window (issue #216): the Vulkan renderer draws into them on the GE thread, or, where it cannot
// start, the software renderer's picture is shown through them from here.
struct Shell::Vulkan {
    std::unique_ptr<vk::Context> context;
    std::unique_ptr<vk::Presenter> presenter;
    // Split screen: the window's size as the main thread last saw it, for the Presenter on the compositor's thread.
    std::atomic<int> window_w{0}, window_h{0};
};

// Split screen: the seats, each player's picture and the compositor that puts them into the window. Destroyed in this
// order: the compositor (stopped), then the pictures and the seats' ViewSwitches; the SeatIOs that point at the hub and
// the sessions whose renderers drew into the ViewSwitches are the shell's and go before.
struct Shell::Split {
    std::unique_ptr<SeatHub> hub;
    struct Seat {
        vk::ViewSwitch target;                 // the session's renderer draws here
        std::unique_ptr<vk::ViewTarget> view;  // where `target` points now
        bool shown{};                          // in the layout (drop-in: joined)
        std::optional<DialogView> panel;       // what show_panel showed last, drawn again into a new view
        std::unique_ptr<DialogOverlay> overlay; // show_panel's
    };
    std::vector<std::unique_ptr<Seat>> seats;
    // Views no longer shown, destroyed once their renderer took another (target) and the queue is done with them.
    struct Retired {
        std::unique_ptr<vk::ViewTarget> view;
        vk::ViewSwitch *target;
    };
    std::vector<Retired> retired;
    bool drop_in{};
    int render_scale{1};
    vk::Compositor::Options options;
    vk::Compositor::Scene scene, scene_set; // what to show, and what the compositor was last given
    // Drop-in: the status panel (three players: the fourth quadrant) and the hint (top right) for the controllers that
    // could join, drawn by the panels thread.
    std::unique_ptr<vk::ViewTarget> status_panel, hint;
    std::unique_ptr<DialogOverlay> panel_overlay;
    std::string panel_shown, hint_shown;
    std::thread panels;
    std::mutex panels_mutex;
    std::condition_variable panels_wake;
    bool panels_stop{};
    std::unique_ptr<vk::Compositor> compositor;
    std::mutex mutex; // the seats' views, retired, scene, the panels
    ~Split() {
        compositor.reset();
        retired.clear();
        seats.clear();
        status_panel.reset();
        hint.reset();
    }
};

namespace {

// The internal resolution for a picture of width x height: just enough for the PSP's picture letterboxed into it.
int fit_scale(int width, int height, int most) {
    const double fit = std::min(static_cast<double>(width) / 480.0, static_cast<double>(height) / 272.0);
    return std::clamp(static_cast<int>(std::ceil(fit - 1e-6)), 1, std::max(most, 1));
}

// The same for a session, which is told what its picture needs: at most what its player chose (LiveSettings::scale_most),
// else `most`.
int fit_session(LiveSettings &live, int width, int height, int most) {
    live.view_scale = fit_scale(width, height, 10);
    const int chosen = live.scale_most;
    return fit_scale(width, height, chosen > 0 ? chosen : most);
}

// `view` drawn by `overlay` at the PSP screen's shape in the middle of a width x height picture (as the in-game dialogs
// are shown), over black when `opaque`, else over nothing (premultiplied).
std::vector<std::uint32_t> draw_dialog(DialogOverlay &overlay, const DialogView &view, int width, int height, bool opaque,
                                       const std::filesystem::path &fonts) {
    const int w = std::max(1, std::min(width, height * 480 / 272)), h = std::max(1, std::min(height, w * 272 / 480));
    std::vector<std::uint32_t> drawn;
    if (!overlay.render(view, w, h, drawn)) {
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true)) std::fprintf(stderr, "[split] no font in %s: the players' prompts show nothing\n", fonts.string().c_str());
    }
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), opaque ? 0xFF000000u : 0u);
    const int x0 = (width - w) / 2, y0 = (height - h) / 2;
    for (int y = 0; y < h && static_cast<std::size_t>(y * w) < drawn.size(); ++y) {
        for (int x = 0; x < w; ++x) {
            // Premultiplied: over black the colour as it is, made opaque.
            const std::uint32_t px = drawn[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)];
            pixels[static_cast<std::size_t>(y0 + y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x0 + x)] =
                opaque ? px | 0xFF000000u : px;
        }
    }
    return pixels;
}

// The hint's size in a window of width x height: the in-game notices' corner (DialogView::Kind::Toast, drawn at the
// PSP screen's shape half the window's height) cut out.
void hint_size(int width, int height, int &w, int &h, int &canvas_w, int &canvas_h) {
    canvas_h = std::max(height / 2, 272);
    canvas_w = canvas_h * 480 / 272;
    w = canvas_w * 200 / 480; // the toast's 176 and its margin of 12, with a little room
    h = canvas_h * 52 / 272;
    w = std::min(w, std::max(width, 1));
    h = std::min(h, std::max(height, 1));
}

std::string clock_now() {
    const std::time_t t = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    char text[8];
    std::snprintf(text, sizeof text, "%02d:%02d", local.tm_hour, local.tm_min);
    return text;
}

} // namespace

// Vulkan's instance, device and swapchain for the window the host opened for it. False (and logged) when any of it
// cannot be had: the caller then uses OpenGL. In split screen the Presenter is used on the compositor's thread, so it
// reads the window's size from what the main thread saw instead of asking the host.
bool Shell::start_vulkan(bool split) {
    host::VulkanWindow window;
    if (!host_->vulkan_window(window)) return false;
    vk::WindowHooks hooks;
    hooks.get_instance_proc_addr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(window.get_instance_proc_addr);
    hooks.instance_extensions = window.instance_extensions;
    hooks.hdr = hdr_;
    hooks.create_surface = [create = window.create_surface](VkInstance instance, VkSurfaceKHR &surface) {
        return create(instance, &surface);
    };
    auto vulkan = std::make_unique<Vulkan>();
    vulkan->context = vk::Context::create(hooks);
    if (vulkan->context) {
        host::Host *host = host_.get();
        if (split) {
            int window_w = 0, window_h = 0;
            host->window_pixel_size(window_w, window_h);
            vulkan->window_w = window_w;
            vulkan->window_h = window_h;
            Vulkan *v = vulkan.get();
            vulkan->presenter = vk::Presenter::create(*vulkan->context, [v](int &w, int &h) {
                w = v->window_w.load(std::memory_order_relaxed);
                h = v->window_h.load(std::memory_order_relaxed);
            });
        } else {
            vulkan->presenter = vk::Presenter::create(*vulkan->context, [host](int &w, int &h) { host->window_pixel_size(w, h); });
        }
    }
    if (!vulkan->presenter) return false;
    if (!split) direct_io_.set_presenter(vulkan->presenter.get());
    vk_ = std::move(vulkan);
    return true;
}
#else
struct Shell::Vulkan {};
struct Shell::Split {
    std::unique_ptr<SeatHub> hub;
};
#endif

Shell::Shell() : host_(host::make_host()), direct_io_(*host_), fonts_(find_font_directory(RuntimeOptions{}.font_directory)) {
    sessions_.push_back(std::make_unique<Session>(direct_io_));
}
Shell::~Shell() = default;

Session &Shell::add_session(std::unique_ptr<SessionIO> io) {
    ios_.push_back(std::move(io));
    sessions_.push_back(std::make_unique<Session>(*ios_.back()));
    sessions_.back()->live.screen_display = sessions_.front()->live.screen_display;
    return *sessions_.back();
}

bool Shell::open(const char *title, bool hidden, int scale, bool gpu, int render_scale, bool fullscreen,
                 TextureFilter texture_filter, int target_fps) {
    // Debugging: MHF_RENDERER=gl|vulkan picks the GPU renderer without the command line.
    if (const char *r = std::getenv("MHF_RENDERER"); r != nullptr && !set_renderer(r)) {
        std::fprintf(stderr, "[frontend] MHF_RENDERER=%s: not a renderer (gl, vulkan)\n", r);
    }
    bool open = false;
    host::HostOptions o;
    o.title = title;
    o.hidden = hidden;
    o.scale = scale;
    o.opengl = gpu;
#if defined(MHF_HAS_VULKAN)
    if (gpu && vulkan_) {
        // Vulkan, or OpenGL in a window made again for it when Vulkan cannot start (no loader, no driver, no
        // Vulkan 1.1 device that can show pictures in the window).
        host::HostOptions v = o;
        v.opengl = false;
        v.vulkan = true;
        const bool opened = host_->open(v);
        if (opened && start_vulkan(false)) {
            open = true;
        } else {
            std::fprintf(stderr, "[frontend] no Vulkan: using OpenGL\n");
            vulkan_ = false;
            open = opened ? host_->reopen_window(o) : host_->open(o);
        }
    } else {
        vulkan_ = false;
        open = host_->open(o);
    }
#else
    vulkan_ = false;
    open = host_->open(o);
#endif
    if (open && fullscreen && !hidden) host_->toggle_fullscreen();
    configure_sessions(open, gpu, render_scale, texture_filter, target_fps, title);
    return open;
}

void Shell::configure_sessions(bool open, bool gpu, int render_scale, TextureFilter texture_filter, int target_fps,
                               const char *title) {
    for (std::size_t k = 0; k < sessions_.size(); ++k) {
        Session &session = *sessions_[k];
        session.open = open;
        session.gpu = gpu;
        session.vulkan = vulkan_;
        session.render_scale = render_scale;
        session.texture_filter = texture_filter;
        session.target_fps = target_fps;
        session.title = title;
        session.target.gl_window = host_->window_handle();
#if defined(MHF_HAS_VULKAN)
        session.target.vk_context = vk_ ? vk_->context.get() : nullptr;
        if (split_) {
            session.target.vk_target = &split_->seats[k]->target;
        } else {
            session.target.vk_target = vk_ ? vk_->presenter.get() : nullptr;
        }
#endif
    }
}

SeatHub *Shell::seat_hub() { return split_ ? split_->hub.get() : nullptr; }

#if defined(MHF_HAS_VULKAN)
bool Shell::open_split(int players, const char *title, bool hidden, int scale, int render_scale, bool fullscreen,
                       TextureFilter texture_filter, int target_fps, bool drop_in) {
    if (const char *r = std::getenv("MHF_RENDERER"); r != nullptr && !set_renderer(r)) {
        std::fprintf(stderr, "[frontend] MHF_RENDERER=%s: not a renderer (gl, vulkan)\n", r);
    }
#if defined(__ANDROID__)
    // Android's touch controls know one session (g_android_frontend, session.cpp).
    std::fprintf(stderr, "[split] split screen is not offered on Android\n");
    return false;
#endif
    if (players < 2 || players > host::kMaxSeats) {
        std::fprintf(stderr, "[split] %d players: split screen is for 2 to %d\n", players, host::kMaxSeats);
        return false;
    }
    if (!vulkan_) {
        std::fprintf(stderr, "[split] split screen needs the Vulkan renderer (--renderer vulkan)\n");
        return false;
    }
    if (split_ || vk_) {
        std::fprintf(stderr, "[split] the window is open already\n");
        return false;
    }
    host::HostOptions o;
    o.title = title;
    o.hidden = hidden;
    o.scale = scale;
    o.vulkan = true;
    if (!host_->open(o) || !start_vulkan(true)) {
        std::fprintf(stderr, "[split] no Vulkan: split screen cannot start\n");
        vulkan_ = false;
        return false;
    }
    if (fullscreen && !hidden) host_->toggle_fullscreen();
    int window_w = 0, window_h = 0;
    host_->window_pixel_size(window_w, window_h);
    vk_->window_w = window_w;
    vk_->window_h = window_h;

    auto split = std::make_unique<Split>();
    split->drop_in = drop_in;
    split->render_scale = std::max(render_scale, 1);
    for (int k = 0; k < players; ++k) split->seats.push_back(std::make_unique<Split::Seat>());
    // Drop-in: player 1 alone at first, and the panels' pictures (made once: the window keeps its size on a console).
    if (drop_in) {
        int hint_w = 0, hint_h = 0, canvas_w = 0, canvas_h = 0;
        hint_size(window_w, window_h, hint_w, hint_h, canvas_w, canvas_h);
        split->hint = vk::ViewTarget::create(*vk_->context, static_cast<std::uint32_t>(hint_w), static_cast<std::uint32_t>(hint_h));
        const ViewRect panel = inset(split_status_panel(3, window_w, window_h), split->options.border);
        split->status_panel = vk::ViewTarget::create(*vk_->context, static_cast<std::uint32_t>(std::max(panel.width, 1)),
                                                     static_cast<std::uint32_t>(std::max(panel.height, 1)));
        if (!split->hint || !split->status_panel) return false;
    }
    const int shown = drop_in ? 1 : players;
    std::vector<vk::ViewTarget *> views;
    for (int k = 0; k < shown; ++k) {
        // Each picture as large as its part of the window (drawn 1:1); the renderer's internal resolution just enough
        // for the PSP's picture letterboxed into it.
        const ViewRect rect = vk::Compositor::view_rect(shown, k, window_w, window_h, split->options);
        Split::Seat &seat = *split->seats[static_cast<std::size_t>(k)];
        seat.view = vk::ViewTarget::create(*vk_->context, static_cast<std::uint32_t>(std::max(rect.width, 1)),
                                           static_cast<std::uint32_t>(std::max(rect.height, 1)));
        if (!seat.view) return false;
        seat.target.set(seat.view.get());
        seat.shown = true;
        views.push_back(seat.view.get());
    }
    split->scene.views = views;
    split->scene_set = split->scene;
    split->compositor = vk::Compositor::create(*vk_->context, *vk_->presenter, split->scene, split->options);
    if (!split->compositor) return false;
    SeatHub::Layout layout;
    layout.border = split->options.border;
    layout.side_by_side = split->options.side_by_side;
    layout.views = shown;
    for (int k = 0; k < players; ++k) {
        const vk::ViewTarget *view = split->seats[static_cast<std::size_t>(k)]->view.get();
        layout.pictures.push_back(view != nullptr ? ViewRect{0, 0, static_cast<int>(view->extent().width), static_cast<int>(view->extent().height)}
                                                  : ViewRect{});
        layout.place.push_back(k < shown ? k : -1);
    }
    split->hub = std::make_unique<SeatHub>(players, std::move(layout));
    const VkExtent2D first = split->seats.front()->view->extent();
    const int first_scale = fit_scale(static_cast<int>(first.width), static_cast<int>(first.height), render_scale);
    if (drop_in) {
        std::fprintf(stderr, "[split] up to %d players in a %dx%d window, players joining and leaving; player 1's picture %ux%u at %dx\n",
                     players, window_w, window_h, first.width, first.height, first_scale);
    } else {
        std::fprintf(stderr, "[split] %d players in a %dx%d window, each picture %ux%u at %dx\n", players, window_w, window_h,
                     first.width, first.height, first_scale);
    }

    // The sessions: one per seat, in place of the first player's (DirectIO).
    sessions_.clear();
    for (int k = 0; k < players; ++k) {
        ios_.push_back(std::make_unique<SeatIO>(*split->hub, k));
        sessions_.push_back(std::make_unique<Session>(*ios_.back()));
        sessions_.back()->live.screen_display = sessions_.front()->live.screen_display;
        sessions_.back()->live.views.store(shown, std::memory_order_relaxed);
    }
    split_ = std::move(split);
    configure_sessions(true, true, render_scale, texture_filter, target_fps, title);
    for (int k = 0; k < players; ++k) {
        const vk::ViewTarget *view = split_->seats[static_cast<std::size_t>(k)]->view.get();
        if (view != nullptr) {
            sessions_[static_cast<std::size_t>(k)]->render_scale =
                fit_session(sessions_[static_cast<std::size_t>(k)]->live, static_cast<int>(view->extent().width),
                            static_cast<int>(view->extent().height), render_scale);
        }
    }
    return true;
}

std::uint64_t Shell::composed_pictures() const { return split_ && split_->compositor ? split_->compositor->pictures() : 0; }

bool Shell::read_player_picture(int k, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height) {
    if (!split_ || k < 0 || k >= static_cast<int>(split_->seats.size())) return false;
    std::lock_guard lock(split_->mutex);
    vk::ViewTarget *view = split_->seats[static_cast<std::size_t>(k)]->view.get();
    return view != nullptr && view->read(rgba, width, height);
}

std::vector<int> Shell::shown_players() const {
    std::vector<int> shown;
    if (!split_) return {0};
    std::lock_guard lock(split_->mutex);
    for (std::size_t k = 0; k < split_->seats.size(); ++k) {
        if (split_->seats[k]->shown) shown.push_back(static_cast<int>(k));
    }
    return shown;
}

std::string Shell::join_hint() const {
    if (!split_) return {};
    std::lock_guard lock(split_->mutex);
    return split_->scene.hint != nullptr ? split_->hint_shown : std::string();
}

Shell::ComposeCost Shell::compose_cost() const {
    if (!split_ || !split_->compositor) return {};
    return {split_->compositor->pictures(), split_->compositor->compose_us(), split_->compositor->longest_compose_us()};
}

// ---- drop-in

void Shell::relayout(int player, bool in) {
    if (!split_ || !split_->drop_in) return;
    std::lock_guard lock(split_->mutex);
    std::vector<int> shown;
    for (std::size_t k = 0; k < split_->seats.size(); ++k) {
        const bool is = static_cast<int>(k) == player ? in : split_->seats[k]->shown;
        if (is) shown.push_back(static_cast<int>(k));
    }
    relayout_locked(shown);
}

void Shell::relayout_locked(const std::vector<int> &shown) {
    Split &sp = *split_;
    const int window_w = vk_->window_w.load(), window_h = vk_->window_h.load();
    const int n = static_cast<int>(shown.size());
    const auto players = sp.seats.size();
    for (const auto &session : sessions_) session->live.views.store(std::max(n, 1), std::memory_order_relaxed);
    SeatHub::Layout layout;
    layout.border = sp.options.border;
    layout.side_by_side = sp.options.side_by_side;
    layout.views = std::max(n, 1);
    layout.pictures.resize(players);
    layout.place.assign(players, -1);
    // The players who no longer play: their pictures go.
    for (std::size_t k = 0; k < players; ++k) {
        Split::Seat &seat = *sp.seats[k];
        if (!seat.shown || std::find(shown.begin(), shown.end(), static_cast<int>(k)) != shown.end()) continue;
        seat.shown = false;
        seat.target.set(nullptr);
        if (seat.view) sp.retired.push_back({std::move(seat.view), &seat.target});
    }
    // The others at their (new) place, with a new picture where its size changed.
    std::vector<vk::ViewTarget *> views, drawn_into;
    for (int i = 0; i < n; ++i) {
        const auto k = static_cast<std::size_t>(shown[static_cast<std::size_t>(i)]);
        Split::Seat &seat = *sp.seats[k];
        const ViewRect rect = vk::Compositor::view_rect(n, i, window_w, window_h, sp.options);
        const int w = std::max(rect.width, 1), h = std::max(rect.height, 1);
        seat.shown = true;
        const bool same = seat.view && static_cast<int>(seat.view->extent().width) == w &&
                          static_cast<int>(seat.view->extent().height) == h;
        if (!same) {
            auto view = vk::ViewTarget::create(*vk_->context, static_cast<std::uint32_t>(w), static_cast<std::uint32_t>(h));
            if (view) {
                if (seat.view) sp.retired.push_back({std::move(seat.view), &seat.target});
                seat.view = std::move(view);
                seat.target.set(seat.view.get());
                // The renderer draws the new size from its next picture on; a game still starting draws at it.
                sessions_[k]->live.scale.store(fit_session(sessions_[k]->live, w, h, sp.render_scale), std::memory_order_relaxed);
                if (seat.target.drawn()) {
                    drawn_into.push_back(seat.view.get());
                } else if (seat.panel) {
                    if (!seat.overlay) seat.overlay = std::make_unique<DialogOverlay>(fonts_);
                    const std::vector<std::uint32_t> pixels = draw_dialog(*seat.overlay, *seat.panel, w, h, true, fonts_);
                    seat.target.show(pixels.data(), w, h, w);
                }
            } else if (!seat.view) {
                std::fprintf(stderr, "[split] player %zu has no picture\n", k + 1);
            }
        }
        if (seat.view) {
            layout.pictures[k] = {0, 0, static_cast<int>(seat.view->extent().width), static_cast<int>(seat.view->extent().height)};
            views.push_back(seat.view.get());
        }
        layout.place[k] = i;
    }
    sp.hub->set_layout(std::move(layout));
    // The games that draw show their new pictures before the compositor takes them (one picture of theirs, ~8 to 33 ms),
    // so that nobody's part of the window is black in between; a game that does not draw now is not waited for long.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    for (vk::ViewTarget *v : drawn_into) {
        while (v->serial() == 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    sp.scene.views = std::move(views);
    sp.scene.panel = n == 3 ? sp.status_panel.get() : nullptr;
    if (n != 3) sp.panel_shown.clear(); // drawn again when it is shown again
    update_panels_locked();             // sets the scene
    if (!sp.compositor->wait_scene(std::chrono::seconds(1))) std::fprintf(stderr, "[split] the compositor is slow to take the new layout\n");
    reap_locked(std::chrono::milliseconds(300));
    std::string players_now;
    for (const int k : shown) players_now += (players_now.empty() ? "" : ", ") + std::to_string(k + 1);
    std::fprintf(stderr, "[split] layout: %d player(s)%s%s, %d picture(s) in all\n", n, n > 0 ? " - " : "", players_now.c_str(),
                 vk::ViewTarget::live());
}

void Shell::reap_locked(std::chrono::milliseconds wait) {
    Split &sp = *split_;
    if (sp.retired.empty()) return;
    // The compositor holds none of them once it took the scene that left them out.
    if (!sp.compositor->wait_scene(wait)) return;
    const auto deadline = std::chrono::steady_clock::now() + wait;
    const auto unused = [](const Split::Retired &r) { return r.target == nullptr || !r.target->uses(r.view.get()); };
    // A renderer takes its new picture at its next one.
    while (!std::all_of(sp.retired.begin(), sp.retired.end(), unused) && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (std::none_of(sp.retired.begin(), sp.retired.end(), unused)) return;
    // What the renderers drew into them before is done once everything submitted so far is.
    if (!vk::wait_for_queue(*vk_->context)) return;
    std::erase_if(sp.retired, unused);
}

void Shell::update_panels_locked() {
    Split &sp = *split_;
    if (!sp.drop_in) return;
    const SeatHub::Roster roster = sp.hub->roster();
    const int n = static_cast<int>(sp.scene.views.size());
    // The hint, while one or two play: who could join, for a few seconds (join_invites.hpp).
    std::string hint;
    if (n >= 1 && n <= 2 && !roster.invited.empty() && !sp.hub->quitting()) {
        std::string names;
        int named = 0;
        for (const std::string &name : roster.invited) {
            if (name.empty() || named == 2) continue;
            names += (named++ > 0 ? ", " : "") + name;
        }
        hint = (names.empty() ? std::string("Press Cross") : names + ": press Cross") + " to play";
    }
    if (hint != sp.hint_shown && sp.hint) {
        if (!hint.empty()) {
            const VkExtent2D e = sp.hint->extent();
            int w = 0, h = 0, canvas_w = 0, canvas_h = 0;
            hint_size(vk_->window_w.load(), vk_->window_h.load(), w, h, canvas_w, canvas_h);
            if (!sp.panel_overlay) sp.panel_overlay = std::make_unique<DialogOverlay>(fonts_);
            DialogView view;
            view.kind = DialogView::Kind::Toast;
            view.title = hint;
            std::vector<std::uint32_t> drawn;
            sp.panel_overlay->render(view, canvas_w, canvas_h, drawn);
            const int ew = static_cast<int>(e.width), eh = static_cast<int>(e.height);
            std::vector<std::uint32_t> pixels(static_cast<std::size_t>(ew) * static_cast<std::size_t>(eh), 0u);
            const int x0 = canvas_w - ew;
            for (int y = 0; y < eh && y < canvas_h; ++y) {
                for (int x = 0; x < ew && x0 + x < canvas_w; ++x) {
                    const std::size_t from = static_cast<std::size_t>(y) * static_cast<std::size_t>(canvas_w) + static_cast<std::size_t>(x0 + x);
                    if (from < drawn.size()) pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(ew) + static_cast<std::size_t>(x)] = drawn[from];
                }
            }
            sp.hint->show(pixels.data(), ew, eh, ew);
        }
        sp.hint_shown = hint;
    }
    // The status panel, with three players: who plays, who could join, the time.
    if (n == 3 && sp.status_panel) {
        DialogView view;
        view.kind = DialogView::Kind::List;
        view.title = "Split screen    " + clock_now();
        view.selected = -1;
        for (std::size_t k = 0; k < roster.seats.size(); ++k) {
            const SeatHub::Roster::Player &p = roster.seats[k];
            if (!p.playing) continue;
            const std::string who = "Player " + std::to_string(k + 1);
            view.items.push_back({p.name.empty() ? who : who + ": " + p.name, p.disconnected ? "Controller disconnected" : "Playing", {}, false});
        }
        for (const std::string &name : roster.waiting) {
            if (view.items.size() >= 4) break;
            view.items.push_back({name.empty() ? "A controller" : name, "Press Cross to play", {}, false});
        }
        if (view.items.size() < 4 && roster.waiting.empty()) {
            view.items.push_back({"One more player", "Press Cross on another controller to play", {}, false});
        }
        std::string key = view.title;
        for (const DialogView::Item &item : view.items) key += "\n" + item.title + "\t" + item.detail;
        if (key != sp.panel_shown) {
            if (!sp.panel_overlay) sp.panel_overlay = std::make_unique<DialogOverlay>(fonts_);
            const VkExtent2D e = sp.status_panel->extent();
            const int w = static_cast<int>(e.width), h = static_cast<int>(e.height);
            const std::vector<std::uint32_t> pixels = draw_dialog(*sp.panel_overlay, view, w, h, true, fonts_);
            sp.status_panel->show(pixels.data(), w, h, w);
            sp.panel_shown = std::move(key);
        }
    }
    // Only what changed is handed over (a new picture of the same view is latched anyway).
    sp.scene.hint = !sp.hint_shown.empty() && n >= 1 && n <= 2 ? sp.hint.get() : nullptr;
    const vk::Compositor::Scene &a = sp.scene, &b = sp.scene_set;
    if (a.views != b.views || a.panel != b.panel || a.hint != b.hint) {
        sp.scene_set = sp.scene;
        sp.compositor->set_scene(sp.scene);
    }
}

void Shell::panels() {
    Split &sp = *split_;
    for (;;) {
        {
            std::unique_lock lock(sp.panels_mutex);
            sp.panels_wake.wait_for(lock, std::chrono::milliseconds(250), [&sp] { return sp.panels_stop; });
            if (sp.panels_stop) return;
        }
        std::lock_guard lock(sp.mutex);
        update_panels_locked();
        reap_locked(std::chrono::milliseconds(0));
    }
}

void Shell::renew_session(int k) {
    std::unique_ptr<Session> &old = sessions_[static_cast<std::size_t>(k)];
    auto fresh = std::make_unique<Session>(old->io);
    fresh->target = old->target;
    fresh->keys = old->keys;
    fresh->pad = old->pad;
    fresh->controls_file = old->controls_file;
    fresh->friends_file = old->friends_file;
    fresh->friend_actions_file = old->friend_actions_file;
    fresh->title = old->title;
    fresh->open = old->open;
    fresh->gpu = old->gpu;
    fresh->vulkan = old->vulkan;
    fresh->render_scale = old->render_scale;
    fresh->texture_filter = old->texture_filter;
    fresh->target_fps = old->target_fps;
    fresh->live.screen_display = old->live.screen_display;
    fresh->live.views.store(old->live.views.load(std::memory_order_relaxed), std::memory_order_relaxed);
    old.reset(); // its dialog worker ends; its game is gone
    old = std::move(fresh);
}
#else
bool Shell::open_split(int players, const char *, bool, int, int, bool, TextureFilter, int, bool) {
    std::fprintf(stderr, "[split] %d players: this build has no Vulkan renderer, which split screen needs\n", players);
    return false;
}

std::uint64_t Shell::composed_pictures() const { return 0; }

bool Shell::read_player_picture(int, std::vector<std::uint32_t> &, std::uint32_t &, std::uint32_t &) { return false; }
std::vector<int> Shell::shown_players() const { return {0}; }
std::string Shell::join_hint() const { return {}; }
Shell::ComposeCost Shell::compose_cost() const { return {}; }
#endif

int Shell::run(std::vector<std::function<int()>> mains) {
    if (mains.empty()) return 0;
    if (!split_) { // one player: on this thread, as always
        const int code = mains.front()();
        sessions_.front()->runtime = nullptr; // gone with its main
        return code;
    }
    if (mains.size() != sessions_.size()) {
        std::fprintf(stderr, "[split] %zu games for %zu players: running %zu\n", mains.size(), sessions_.size(),
                     std::min(mains.size(), sessions_.size()));
    }
    SeatHub::Games games;
    games.at_once = true;
    games.start = [&mains](int k, const host::GamepadInfo &) {
        return static_cast<std::size_t>(k) < mains.size() ? mains[static_cast<std::size_t>(k)]() : 0;
    };
    return run_split(std::move(games));
}

int Shell::run(std::function<int(int player, const host::GamepadInfo &pad)> start, bool at_once) {
    if (!split_) { // one player: on this thread, as always
        const std::uint64_t id = host_->initial_gamepad();
        const int code = start(0, id != 0 ? host::gamepad_info(*host_, id) : host::GamepadInfo{});
        sessions_.front()->runtime = nullptr; // gone with its main
        return code;
    }
    SeatHub::Games games;
    games.at_once = at_once;
    games.start = [this, start = std::move(start)](int k, const host::GamepadInfo &pad) {
        if (k > 0) {
            DialogView view;
            view.kind = DialogView::Kind::Progress;
            view.title = "Player " + std::to_string(k + 1);
            view.message = pad.name.empty() ? "Starting the game" : pad.name;
            show_panel(k, view);
        }
        return start(k, pad);
    };
    games.waiting = [this](int k, const std::string &prompt) {
        DialogView view;
        view.kind = DialogView::Kind::Message;
        view.title = "Player " + std::to_string(k + 1);
        view.message = prompt;
        show_panel(k, view);
    };
    return run_split(std::move(games));
}

#if defined(MHF_HAS_VULKAN)
int Shell::run_split(SeatHub::Games games) {
    SeatHub &hub = *split_->hub;
    // Each game's runtime is gone with its main: the session no longer stops its renderer.
    games.start = [this, start = std::move(games.start)](int k, const host::GamepadInfo &pad) {
        struct Gone {
            Session &session;
            ~Gone() { session.runtime = nullptr; }
        } gone{*sessions_[static_cast<std::size_t>(k)]};
        return start(k, pad);
    };
    games.poll = [this] {
        const bool open = host_->poll();
        int w = 0, h = 0;
        host_->window_pixel_size(w, h);
        vk_->window_w.store(w, std::memory_order_relaxed);
        vk_->window_h.store(h, std::memory_order_relaxed);
        return open;
    };
    if (split_->drop_in) {
        // A player joining gets their part of the window before their game starts; one leaving gives it back once their
        // game is gone, and the seat gets a fresh session for whoever joins it next.
        games.drop_in = true;
        games.joined = [this](int k, const host::GamepadInfo &) {
            Split::Seat &seat = *split_->seats[static_cast<std::size_t>(k)];
            seat.target.reset();
            {
                std::lock_guard lock(split_->mutex);
                seat.panel.reset();
            }
            relayout(k, true);
            const int scale = sessions_[static_cast<std::size_t>(k)]->live.scale.exchange(0);
            if (scale > 0) sessions_[static_cast<std::size_t>(k)]->render_scale = scale; // not running yet: its renderer starts at it
        };
        games.left = [this](int k) {
            relayout(k, false);
            std::lock_guard lock(split_->mutex); // nothing else looks at the seat's session meanwhile
            renew_session(k);
        };
        split_->panels = std::thread([this] { panels(); });
    }
    split_->compositor->start();
    const int first = hub.run_games(*host_, std::move(games));
    if (split_->panels.joinable()) {
        {
            std::lock_guard lock(split_->panels_mutex);
            split_->panels_stop = true;
        }
        split_->panels_wake.notify_all();
        split_->panels.join();
    }
    split_->compositor->stop();
    const host::AudioMixer::Stats &audio = hub.audio_stats();
    const ComposeCost cost = compose_cost();
    std::fprintf(stderr, "[split] done: %llu pictures composed (%.2f ms each on average, the longest %.2f ms), sound: %llu frames "
                         "mixed, %llu starved\n",
                 static_cast<unsigned long long>(cost.pictures), cost.pictures > 0 ? cost.total_us / 1000.0 / static_cast<double>(cost.pictures) : 0.0,
                 cost.longest_us / 1000.0, static_cast<unsigned long long>(audio.mixed), static_cast<unsigned long long>(audio.starved));
    return first;
}

void Shell::show_panel(int k, const DialogView &view) {
    if (!split_ || k < 0 || k >= static_cast<int>(split_->seats.size())) return;
    std::lock_guard lock(split_->mutex); // a layout change makes the picture anew
    Split::Seat &seat = *split_->seats[static_cast<std::size_t>(k)];
    seat.panel = view;
    if (!seat.view) return;
    if (!seat.overlay) seat.overlay = std::make_unique<DialogOverlay>(fonts_);
    const VkExtent2D extent = seat.view->extent();
    const int width = static_cast<int>(extent.width), height = static_cast<int>(extent.height);
    const std::vector<std::uint32_t> pixels = draw_dialog(*seat.overlay, view, width, height, true, fonts_);
    seat.target.show(pixels.data(), width, height, width); // not once the game draws there
}

int Shell::choose(int k, const std::string &title, const std::vector<std::string> &options) {
    if (!split_ || options.empty() || k < 0 || k >= static_cast<int>(sessions_.size())) return -1;
    SessionIO &io = sessions_[static_cast<std::size_t>(k)]->io;
    SeatHub &hub = *split_->hub;
    DialogView view;
    view.kind = DialogView::Kind::List;
    view.title = title;
    for (const std::string &option : options) view.items.push_back({option, {}, {}, false});
    view.hint = "Up and down: choose    Cross: OK";
    const auto up = [](const host::GamepadState &p) { return p.up || p.left_y < -0.5f; };
    const auto down = [](const host::GamepadState &p) { return p.down || p.left_y > 0.5f; };
    host::GamepadState last = io.input(); // a button still held from joining does not count
    int selected = 0;
    bool shown = false;
    while (!hub.quitting()) {
        const host::GamepadState pad = io.input();
        const int before = selected;
        if (up(pad) && !up(last)) selected = std::max(selected - 1, 0);
        if (down(pad) && !down(last)) selected = std::min(selected + 1, static_cast<int>(options.size()) - 1);
        if (pad.south && !last.south) return selected;
        last = pad;
        if (!shown || selected != before) {
            view.selected = selected;
            ++view.version;
            show_panel(k, view);
            shown = true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    return -1;
}
#else
int Shell::run_split(SeatHub::Games games) { return games.start ? games.start(0, {}) : 0; }
void Shell::show_panel(int, const DialogView &) {}
int Shell::choose(int, const std::string &, const std::vector<std::string> &) { return -1; }
#endif

} // namespace mhf::psp
