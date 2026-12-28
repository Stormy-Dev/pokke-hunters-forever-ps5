// SPDX-License-Identifier: GPL-3.0-or-later
#include "title_code.hpp"

#if defined(MHF_WITH_DIRECT_CODE)
#include "game_code.hpp" // MHForever's, games/mhfu/direct

#include <system_error>
#elif defined(MHF_WITH_GAME_MODULE)
#include "module_programs.hpp"
#include "title_log.hpp"
#endif

namespace mhf::ps5 {
namespace {

#if defined(MHF_WITH_DIRECT_CODE)

constexpr unsigned kThreads = 8; // more gain nothing

class TranslatedHere final : public GameCode {
public:
    bool ready(const std::string &disc, const std::filesystem::path &folder, const std::filesystem::path &executable) override {
        return mhfu::game_code_ready(disc, title_code_file(folder, disc), executable);
    }
    std::vector<SetupStep> steps() const override { return mhfu::game_code_steps(); }
    SetupError make(const std::filesystem::path &image, const psp::setup::PreparedDisc &disc, const std::filesystem::path &folder,
                    const psp::setup::Control &control) override {
        return mhfu::make_game_code(image, disc, folder / "executable.elf", title_code_file(folder, disc.release->disc_id), kThreads, control);
    }
    bool can_be_made_again() const override { return true; }
    void forget(const std::filesystem::path &folder) override {
        std::error_code ec;
        std::filesystem::remove(title_code_file(folder, folder.filename().string()), ec);
    }
};

#elif defined(MHF_WITH_GAME_MODULE)

class ModuleFromPc final : public GameCode {
public:
    bool ready(const std::string &disc, const std::filesystem::path &folder, const std::filesystem::path &executable) override {
        const auto result = mhfu::check_game_module(disc, title_code_file(folder, disc), executable);
        if (!result) tlog("info game module of a PC, %s: %s", disc.c_str(), result.message.c_str());
        return static_cast<bool>(result);
    }
    std::vector<SetupStep> steps() const override { return {SetupStep::extract}; }
    SetupError make(const std::filesystem::path &image, const psp::setup::PreparedDisc &disc, const std::filesystem::path &folder,
                    const psp::setup::Control &control) override {
        if (SetupError error = psp::setup::extract_disc(image, disc, [](mhfu::ExtractedOverlay &&) { return true; }, control)) return error;
        // The executable may only be there since now.
        if (ready(disc.release->disc_id, folder, folder / "executable.elf")) return {};
        return {SetupErrorCode::translate_failed, "There is no game module for this version of the app.", "Copy the one made on a PC (ps5/tools/push-module.sh)."};
    }
};

#else

class CodeInProgram final : public GameCode {
public:
    bool ready(const std::string &, const std::filesystem::path &, const std::filesystem::path &) override { return true; }
    std::vector<SetupStep> steps() const override { return {}; }
    SetupError make(const std::filesystem::path &, const psp::setup::PreparedDisc &, const std::filesystem::path &, const psp::setup::Control &) override { return {}; }
};

#endif

} // namespace

#if defined(MHF_WITH_DIRECT_CODE)
std::unique_ptr<GameCode> game_code() { return std::make_unique<TranslatedHere>(); }
const char *game_code_name() { return "translated on the console"; }
std::filesystem::path title_code_file(const std::filesystem::path &folder, const std::string &disc) { return folder / ("mhfu-" + disc + ".code"); }
#elif defined(MHF_WITH_GAME_MODULE)
std::unique_ptr<GameCode> game_code() { return std::make_unique<ModuleFromPc>(); }
const char *game_code_name() { return "a game module made on a PC (development only)"; }
std::filesystem::path title_code_file(const std::filesystem::path &folder, const std::string &disc) { return folder / ("mhfu-" + disc + ".so"); }
#else
std::unique_ptr<GameCode> game_code() { return std::make_unique<CodeInProgram>(); }
const char *game_code_name() { return "in the program"; }
std::filesystem::path title_code_file(const std::filesystem::path &, const std::string &) { return {}; }
#endif

} // namespace mhf::ps5
