// The program without recompiled code (MHF_MHFU_MODULE, docs/24-game-module.md): mhfu_programs(), which the generated code
// defines otherwise, takes the programs from the game module.
#include "module_programs.hpp"

#include "mhfu_module_releases.hpp" // MHF_MHFU_RELEASES: {checksum of its module, disc, "", number of the checksum}, ... (CMakeLists.txt)
#include "mhfu_region_data.hpp"
#include "code_file.hpp"
#include "image.hpp"
#include "mhf/psp/runtime.hpp"
#include "psprecomp/sha256.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace mhf::mhfu {
namespace {

constexpr psp::module::Expected kReleases[] = {MHF_MHFU_RELEASES};

// The release the program plays: the only one, or the one it chose at its start.
const psp::module::Expected &release() {
#if defined(MHF_REGION_DISCS)
    namespace region = psp::generated::mhfu_region_data;
    static_assert([] {
        if (std::size(kReleases) != region::kDiscs.size()) return false;
        for (std::size_t i = 0; i < region::kDiscs.size(); ++i) {
            if (kReleases[i].disc != region::kDiscs[i]) return false;
        }
        return true;
    }(), "the region data is of other discs: make it again for those of MHF_MHFU_DISC, in that order");
    return kReleases[psp::chosen_release()];
#else
    static_assert(std::size(kReleases) == 1);
    return kReleases[0];
#endif
}

// `use` with what a module for this release and this executable.elf must say.
template <class Use>
psp::module::Result with_executable(psp::module::Expected expected, const std::filesystem::path &executable, Use use) {
    std::string sum;
    try {
        sum = psprecomp::sha256_file(executable);
    } catch (const std::exception &) { // none to compare with: no module is taken, but what else is wrong with it is told first
    }
    expected.executable = sum;
    return use(expected);
}

// Of the runtimes that will run the code (host/main.cpp leaves it as it is).
std::uint32_t ram() { return psp::RuntimeOptions{}.ram_size; }

} // namespace

std::string game_module_name() { return "mhfu-" + std::string(release().disc) + ".so"; }

std::filesystem::path game_module_path() {
    if (const char *named = std::getenv("MHF_GAME_MODULE"); named != nullptr && named[0] != '\0') return named;
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / game_module_name();
}

psp::module::Result load_game_module(const std::filesystem::path &path, const std::filesystem::path &executable) {
    // Split screen starts every player's game on a thread of its own: the first loads, the others wait and find it there. One that
    // was refused leaves nothing behind, and the next tries again.
    static std::mutex loading;
    const std::lock_guard lock(loading);
    if (!psp::module::game_programs().empty()) return {};
    // Direct code (docs/25-direct-code.md) is told from a module by its first bytes.
    alignas(psp::direct::Image) static char place[sizeof(psp::direct::Image)];
    static psp::direct::Image &image = *new (place) psp::direct::Image; // never destroyed: guest threads may still be in it as the process ends
    if (auto look = load_code_file(release().disc, path, executable, image, ram()); look.direct) {
        if (!look.result) return look.result;
        psp::module::set_game_programs(image.programs());
        std::fprintf(stderr, "[direct] %s: %zu programs, %zu MiB at %p\n", path.string().c_str(), image.programs().size(), image.memory().size() >> 20u,
                     static_cast<const void *>(image.memory().data()));
        return look.result;
    }
    return with_executable(release(), executable, [&](const psp::module::Expected &expected) { return psp::module::load_game(path, expected); });
}

psp::module::Result check_game_module(std::string_view disc, const std::filesystem::path &path, const std::filesystem::path &executable) {
    for (const auto &r : kReleases) {
        if (r.disc != disc) continue;
        if (auto look = look_at_code_file(r.disc, path, executable); look.direct) return look.result;
        return with_executable(r, executable, [&](const psp::module::Expected &expected) {
            psp::module::Image image;
            return image.load(path, expected, false);
        });
    }
    return {psp::module::Problem::OtherDisc, "this program does not play " + std::string(disc)};
}

} // namespace mhf::mhfu

namespace mhf::psp::generated {

std::span<const Program *const> mhfu_programs();
std::span<const Program *const> mhfu_programs() {
    if (module::game_programs().empty()) throw std::logic_error("no game module is loaded (mhfu::load_game_module)");
    return module::game_programs();
}

} // namespace mhf::psp::generated
