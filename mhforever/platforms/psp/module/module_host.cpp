// The program's side of a game module: what the module may import (module_imports.inc), and the one module of the process.
#include "game_module.hpp"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <version>

// By symbol name and not as C++ functions: the compiler's own (__cxa_guard_acquire) have no declaration to take.
#define MHF_IMPORT_2(name, line) extern "C" char mhf_import_##line[] __asm__(#name);
#define MHF_IMPORT_1(name, line) MHF_IMPORT_2(name, line)
#define MHF_IMPORT(name) MHF_IMPORT_1(name, __LINE__)
#include "module_imports.inc"
#undef MHF_IMPORT
#undef MHF_IMPORT_1
#undef MHF_IMPORT_2

namespace mhf::psp::module {
namespace {

struct Import {
    std::string_view name;
    void *address;
};
#define MHF_IMPORT_2(name, line) {#name, mhf_import_##line},
#define MHF_IMPORT_1(name, line) MHF_IMPORT_2(name, line)
#define MHF_IMPORT(name) MHF_IMPORT_1(name, __LINE__)
const Import kImports[] = {
#include "module_imports.inc"
};

std::mutex g_lock;
std::span<const Program *const> g_programs;

} // namespace

void *import_address(std::string_view name) noexcept {
    const auto it = std::find_if(std::begin(kImports), std::end(kImports), [&](const Import &i) { return i.name == name; });
    return it != std::end(kImports) ? it->address : nullptr;
}

void set_game_programs(std::span<const Program *const> programs) noexcept {
    const std::lock_guard lock(g_lock);
    if (g_programs.empty()) g_programs = programs;
}

Result load_game(const std::filesystem::path &path, const Expected &expected) {
    const std::lock_guard lock(g_lock);
    if (!g_programs.empty()) return {};
    static Image &image = *new Image; // never freed: guest threads may still be in it as the process ends
    if (Result r = image.load(path, expected); !r) return r;
    std::size_t count = 0;
    const Program *const *programs = image.info()->programs(&count);
    if (count == 0) return {Problem::Damaged, "the game module holds no program"};
    g_programs = {programs, count};
    std::fprintf(stderr, "[module] %s: %zu programs, %zu MiB at %p\n", path.string().c_str(), count, image.size() >> 20u, image.base());
    return {};
}

std::span<const Program *const> game_programs() noexcept {
    const std::lock_guard lock(g_lock);
    return g_programs;
}

} // namespace mhf::psp::module
