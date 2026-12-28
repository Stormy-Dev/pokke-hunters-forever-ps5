// Runs a homebrew program (our own PSP test programs) as direct code, translated right here and passed through its file format.
//
// usage: mhf_direct_homebrew <program.elf> [--memstick <dir>] [--threads <n>]
#include "file.hpp"
#include "image.hpp"
#include "programs.hpp"
#include "translate.hpp"

#include "mhf/psp/runtime.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

using namespace mhf::psp;

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <program.elf> [--memstick <dir>] [--threads <n>]\n", argv[0]);
        return 2;
    }
    RuntimeOptions options;
    direct::TranslateOptions how;
    for (int i = 2; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--memstick") == 0) options.memstick_root = argv[i + 1];
        else if (std::strcmp(argv[i], "--threads") == 0) how.threads = static_cast<unsigned>(std::atoi(argv[i + 1]));
    }
    try {
        const auto start = std::chrono::steady_clock::now();
        const auto elf = psprecomp::Elf32Image::from_file(argv[1]);
        psprecomp::GuestMemory memory(64u * 1024u * 1024u);
        recomp::Programs programs{memory, "homebrew", recomp::load_executable(elf, memory), {}, {}, {}};
        std::vector<direct::Code> code;
        recomp::emit_programs(programs, [&](const recomp::ProgramInput &input, const recomp::Analysis &analysis, const recomp::EmitOptions &o) {
            code.push_back(*direct::translate(input, analysis, o, how));
        });
        const auto file = direct::write_file(code, {"test", "TEST00001", "none"});
        std::fprintf(stderr, "[direct] %zu functions, %zu bytes of code, %zu left to the interpreter, %.1f ms\n", code[0].functions.size(),
                     code[0].code.size(), code[0].interpreted.size(),
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());

        Runtime runtime{options};
        runtime.load_elf(argv[1]);
        static direct::Image image; // guest threads may be in it as the process ends
        if (const auto r = image.load(file, {"test", "TEST00001", "none"}, runtime.memory().size()); !r) {
            std::fprintf(stderr, "error: %s\n", r.message.c_str());
            return 1;
        }
        return runtime.run(*image.programs()[0], "ms0:/PSP/GAME/direct/EBOOT.PBP");
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
