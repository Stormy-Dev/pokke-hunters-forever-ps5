// The file of the game's code from the look whether it fits to the loader: read once, let go of when it changed, and an error
// whichever allocation fails. The code in it is made up.
#include "check.hpp"
#include "code_file.hpp"
#include "file.hpp"
#include "game_translation.hpp"

#include "psprecomp/sha256.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>
#include <vector>

static thread_local long g_fail_at = 0; // the nth allocation of this thread from now fails
static void *allocate(std::size_t n) {
    if (g_fail_at > 0 && --g_fail_at == 0) throw std::bad_alloc();
    if (void *p = std::malloc(n != 0 ? n : 1)) return p;
    throw std::bad_alloc();
}
void *operator new(std::size_t n) { return allocate(n); }
void *operator new[](std::size_t n) { return allocate(n); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

namespace fs = std::filesystem;
using namespace mhf;
using psp::module::Problem;

int main() {
    constexpr std::string_view kDisc = "ULUS10391";
    constexpr std::uint32_t kRam = 64u << 20u;
    const fs::path folder = fs::temp_directory_path() / "mhf_code_file";
    fs::remove_all(folder);
    fs::create_directories(folder);
    const fs::path executable = folder / "executable.elf", file = folder / "game.code";
    std::ofstream(executable, std::ios::binary) << "made up";
    const auto write = [&](std::string_view overlays) {
        psp::direct::Code code;
        code.name = "test";
        code.enter_size = 1;
        code.code = {0xC3, 0xC3};
        code.functions = {{0x08804000u, 1u}};
        const auto bytes = psp::direct::write_file({&code, 1}, {mhfu::direct_version(kDisc), kDisc, psprecomp::sha256_file(executable), overlays});
        std::ofstream(file, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    };

    MHF_CHECK(!mhfu::look_at_code_file(kDisc, file, executable).direct); // none there
    write("one");
    auto look = mhfu::look_at_code_file(kDisc, file, executable);
    MHF_CHECK(look.direct && look.result && look.overlays == "one");
    MHF_CHECK(mhfu::look_at_code_file("ULES01213", file, executable).result.problem == Problem::OtherVersion);
    MHF_CHECK(mhfu::look_at_code_file(kDisc, file, folder / "none").result.problem == Problem::OtherExecutable);

    // Another file since the look: not the one that was kept.
    MHF_CHECK(mhfu::look_at_code_file(kDisc, file, executable).result);
    write("another");
    look = mhfu::look_at_code_file(kDisc, file, executable);
    MHF_CHECK(look.result && look.overlays == "another");
    {
        psp::direct::Image image;
        MHF_CHECK(mhfu::load_code_file(kDisc, file, executable, image, kRam).result && image.programs().size() == 1);
    }
    std::ofstream(file, std::ios::binary | std::ios::app) << "x";
    MHF_CHECK(mhfu::look_at_code_file(kDisc, file, executable).result.problem == Problem::Damaged);
    write("one");

    // With the look before and without it.
    for (const bool looked : {false, true}) {
        long tries = 0;
        for (bool done = false; !done; ++tries) {
            mhfu::forget_code_file();
            if (looked) MHF_CHECK(mhfu::look_at_code_file(kDisc, file, executable).result);
            psp::direct::Image image;
            mhfu::CodeFileLook r;
            bool escaped = false;
            g_fail_at = tries + 1;
            try {
                r = mhfu::load_code_file(kDisc, file, executable, image, kRam);
            } catch (...) {
                escaped = true;
            }
            done = g_fail_at > 0;
            g_fail_at = 0;
            MHF_CHECK(!escaped && r.direct);
            MHF_CHECK(done ? static_cast<bool>(r.result) : r.result.problem == Problem::System);
        }
        MHF_CHECK(tries > 10);
    }
    fs::remove_all(folder);
    return test::finish("mhfu_code_file");
}
