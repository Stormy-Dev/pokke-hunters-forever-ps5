// SPDX-License-Identifier: GPL-3.0-or-later
#include "sharp_textures.hpp"

#include "sharp_pack.hpp"
#include "upscale_net.hpp"

#include <chrono>
#include <cstdlib>
#include <system_error>
#include <utility>

#if defined(MHF_PS5_CONSOLE)
extern "C" const void *ps5_vk_get_instance_proc_addr(void); // shell/main.c
#endif

namespace mhf::ps5 {
namespace {

class Sharp final : public SharpTextures {
public:
    Sharp(std::filesystem::path model, std::function<void(const std::string &)> log, PFN_vkGetInstanceProcAddr gipa) : model_(std::move(model)), log_(std::move(log)), gipa_(gipa) {}
    // The number goes up when there are more of them, or the way they are made changes. 2: the menus, the display and the maps too.
    std::filesystem::path file(const std::filesystem::path &folder) const override {
        const char *test = std::getenv("MHF_SHARP_FILE"); // for tests: not the player's
        return folder / (test != nullptr ? test : "sharpened-2.zip");
    }
    int minutes() const override { return 2; }
    std::uint64_t bytes() const override { return kSharpPackBytes; }
    SetupError make(const std::filesystem::path &image, const std::filesystem::path &executable, const std::filesystem::path &folder, const psp::setup::Control &control, const std::function<float()> &rest) override {
        using Clock = std::chrono::steady_clock;
        std::string error;
        const auto since = Clock::now();
        const auto net = UpscaleNet::open(gipa_, model_, error);
        if (net == nullptr) return log_("textures: " + error), SetupError{SetupErrorCode::textures_failed, {}, {}};
        log_("textures: the network runs on " + net->device() + ", there after " + std::to_string(ms(since)) + " ms");
        net->pace(rest);
        std::uint64_t texels = 0, runs = 0, spent = 0;
        SharpPackJob job;
        job.image = image;
        job.executable = executable;
        job.file = file(folder);
        job.max_texels = net->max_texels();
        // What was made before stays as it is: only the new ones are left to make.
        const std::filesystem::path part = std::filesystem::path(job.file) += ".part";
        for (const char *before : {"sharpened-1.zip", "sharpened-1.zip.part"}) {
            std::error_code ec;
            if (std::getenv("MHF_SHARP_FILE") == nullptr && !std::filesystem::exists(part, ec) && std::filesystem::exists(folder / before, ec)) std::filesystem::rename(folder / before, part, ec);
        }
        job.log = log_;
        if (rest) job.threads = 1; // the game needs the processor
        if (const char *limit = std::getenv("MHF_SHARP_LIMIT"); limit != nullptr) job.limit = static_cast<std::size_t>(std::atoll(limit)); // for a short run
        job.upscale = [&](std::span<const std::uint8_t> rgb, std::uint32_t width, std::uint32_t height, std::uint32_t pictures, std::vector<std::uint8_t> &out) {
            const auto start = Clock::now();
            const bool good = net->run(rgb, width, height, pictures, out, error);
            if (!good) log_("textures: " + error);
            spent += static_cast<std::uint64_t>(ms(start));
            texels += std::uint64_t{width} * height * pictures;
            if (++runs == 10 || runs % (rest ? 25 : 250) == 0) log_("textures: " + std::to_string(texels / 1000) + " thousand texels, " + std::to_string(spent * 1'000'000 / texels) + " ns each, " + std::to_string(ms(since) / 1000) + " s so far, longest step " + std::to_string(net->longest()) + " us" + (rest ? ", rest " + std::to_string(rest()).substr(0, 4) : ""));
            return good;
        };
        return make_sharp_pack(job, control);
    }

private:
    static long long ms(std::chrono::steady_clock::time_point since) { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since).count(); }
    std::filesystem::path model_;
    std::function<void(const std::string &)> log_;
    PFN_vkGetInstanceProcAddr gipa_;
};

} // namespace

std::unique_ptr<SharpTextures> sharp_textures(const std::filesystem::path &model, std::function<void(const std::string &)> log, PFN_vkGetInstanceProcAddr gipa) {
    std::error_code ec;
#if defined(MHF_PS5_CONSOLE)
    if (gipa == nullptr) gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(const_cast<void *>(ps5_vk_get_instance_proc_addr()));
#endif
    if (gipa == nullptr || !std::filesystem::is_regular_file(model, ec)) return nullptr;
    return std::make_unique<Sharp>(model, std::move(log), gipa);
}

} // namespace mhf::ps5
