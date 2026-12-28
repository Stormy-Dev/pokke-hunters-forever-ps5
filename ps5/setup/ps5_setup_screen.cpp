// SPDX-License-Identifier: GPL-3.0-or-later
// The setup screen's display, controller, language and drives on the console. The display is the presenter of the software renderer
// (host/vk_presenter.hpp): one upload and one blit, nothing to compile. It is closed before the game opens its own.
#include "setup_screen.hpp"

#include "vk_presenter.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>

extern "C" const void *ps5_vk_get_instance_proc_addr(void); // shell/main.c
extern "C" { // shell/pad.c
struct ps5_pad_state {
    std::uint32_t buttons;
    std::uint8_t left_x, left_y, right_x, right_y;
    std::uint8_t left_trigger, right_trigger;
    std::uint8_t touch_count;
    std::uint8_t touch_id;
    std::uint16_t touch_x, touch_y;
    std::int32_t connected;
};
int ps5_pad_init(std::int32_t *detail);
std::int32_t ps5_pad_initial_user(void);
std::int32_t ps5_pad_open_user(std::int32_t user);
int ps5_pad_read_handle(std::int32_t handle, ps5_pad_state *out);
void ps5_pad_close_handle(std::int32_t handle);
}
extern "C" std::int32_t sceSystemServiceParamGetInt(std::int32_t id, std::int32_t *value);

namespace mhf::ps5 {
namespace {

class VulkanDisplay final : public SetupDisplay {
public:
    bool open(int &width, int &height) override {
        VkPresenter::Options options;
        options.target_w = 3840;
        options.target_h = 2160;
        options.want_mhz = 119880; // the game's mode (host/ps5_host.cpp): no change of it, and no black TV, on the way there
        options.app_name = "Pokke Hunters Forever";
        const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(const_cast<void *>(ps5_vk_get_instance_proc_addr()));
        if (!presenter_.open(gipa, options, [](const std::string &line) { std::fprintf(stderr, "[setup] %s\n", line.c_str()); })) return false;
        width = presenter_.target_width();
        height = presenter_.target_height();
        return true;
    }
    bool show(const std::uint32_t *pixels, int width, int height) override {
        if (!presenter_.present(pixels, width, height, width)) return false;
        // Every second refresh of a fast display is enough, and leaves the processor to the work: a little less than two, the display's own wait does the rest.
        std::this_thread::sleep_until(next_);
        next_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
        return true;
    }
    void close() override { presenter_.close(); }

private:
    VkPresenter presenter_;
    std::chrono::steady_clock::time_point next_{};
};

class Pad {
public:
    Pad() {
        std::int32_t detail = 0;
        ready_ = ps5_pad_init(&detail) == 0;
        if (!ready_) std::fprintf(stderr, "[setup] no controller service (0x%08x)\n", static_cast<unsigned>(detail));
    }
    ~Pad() {
        if (handle_ >= 0) ps5_pad_close_handle(handle_);
    }
    Pad(const Pad &) = delete;
    Pad &operator=(const Pad &) = delete;

    std::uint32_t buttons() {
        using Clock = std::chrono::steady_clock;
        if (!ready_) return 0;
        if (handle_ < 0) { // not always there when a title has just started, and gone when it is switched off
            if (Clock::now() < next_try_) return 0;
            next_try_ = Clock::now() + std::chrono::milliseconds(500);
            handle_ = ps5_pad_open_user(ps5_pad_initial_user());
            if (handle_ < 0) return 0;
        }
        ps5_pad_state state{};
        const int result = ps5_pad_read_handle(handle_, &state);
        if (result < 0) handle_ = -1, held_ = 0; // closed there
        else if (result > 0) held_ = state.connected != 0 ? state.buttons : 0;
        return held_;
    }

private:
    bool ready_{};
    std::int32_t handle_{-1};
    std::uint32_t held_{};
    std::chrono::steady_clock::time_point next_try_{};
};

} // namespace

SetupPad ps5_setup_pad() {
    return [pad = std::make_shared<Pad>()] { return pad->buttons(); };
}

std::unique_ptr<SetupDisplay> ps5_setup_display() { return std::make_unique<VulkanDisplay>(); }

SetupLanguage ps5_setup_language() {
    constexpr std::int32_t kLanguage = 1; // SCE_SYSTEM_SERVICE_PARAM_ID_LANG as on the PS4; not yet seen on the PS5
    std::int32_t value = -1;
    const std::int32_t result = sceSystemServiceParamGetInt(kLanguage, &value);
    std::fprintf(stderr, "[setup] system language %d (0x%08x)\n", value, static_cast<unsigned>(result));
    return result == 0 ? setup_language(value) : SetupLanguage::english;
}

SetupDrives ps5_setup_drives() {
    using psp::setup::Medium;
    // A title sees what ShadowMountPlus shows it (from 1.7beta4 on): without it there is no /mnt.
    SetupDrives found{{{"/data", Medium::internal}}, true};
    std::error_code ec;
    found.visible = std::filesystem::is_directory("/mnt", ec);
    const auto add = [&](const std::string &root, Medium medium) {
        if (std::filesystem::is_directory(root, ec)) found.drives.push_back({root, medium});
    };
    add("/mnt/ext1", Medium::m2);
    for (int i = 0; i < 8; ++i) add("/mnt/usb" + std::to_string(i), Medium::usb);
    add("/mnt/ext0", Medium::usb);
    return found;
}

} // namespace mhf::ps5
