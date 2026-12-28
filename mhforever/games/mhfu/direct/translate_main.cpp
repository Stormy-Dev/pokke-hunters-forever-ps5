// mhfu_translate: recompiles the game from files as a console does it from the disc, for tests and measurements on a PC.
//
// usage: mhfu_translate --disc <id> --exe <executable.elf> --overlays <overlays.toml> --out <file> [--threads <n>]
#include "game_translation.hpp"

#include "psprecomp/sha256.hpp"

#include <sys/resource.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <string>

using namespace mhf::mhfu;

int main(int argc, char **argv) {
    std::string disc, exe, overlays, out;
    TranslationOptions options;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--disc") == 0) disc = argv[i + 1];
        else if (std::strcmp(argv[i], "--exe") == 0) exe = argv[i + 1];
        else if (std::strcmp(argv[i], "--overlays") == 0) overlays = argv[i + 1];
        else if (std::strcmp(argv[i], "--out") == 0) out = argv[i + 1];
        else if (std::strcmp(argv[i], "--threads") == 0) options.threads = static_cast<unsigned>(std::atoi(argv[i + 1]));
    }
    if (disc.empty() || exe.empty() || overlays.empty() || out.empty()) {
        std::fprintf(stderr, "usage: %s --disc <id> --exe <executable.elf> --overlays <overlays.toml> --out <file> [--threads <n>]\n", argv[0]);
        return 2;
    }
    try {
        TranslationInput input;
        input.disc = disc;
        std::ifstream in(exe, std::ios::binary);
        input.executable.assign(std::istreambuf_iterator<char>(in), {});
        input.executable_sha256 = psprecomp::sha256_file(exe);
        input.overlays = mhf::psp::recomp::load_overlays(overlays, kProgramName);
        const auto start = std::chrono::steady_clock::now();
        const auto result = translate_game(std::move(input), options);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        for (const auto &w : result.warnings) std::fprintf(stderr, "warning: %s\n", w.c_str());
        for (const auto &f : result.interpreted) std::printf("interpreted %s\n", f.c_str());
        std::ofstream file(out, std::ios::binary);
        file.write(result.file.data(), static_cast<std::streamsize>(result.file.size()));
        file.close();
        if (!file) throw std::runtime_error("cannot write " + out);
        rusage usage{};
        getrusage(RUSAGE_SELF, &usage);
        std::printf("%zu functions, %zu to the interpreter, %.1f MiB of code, file %.1f MiB, %.1f s with %u threads, %.0f MiB of memory at most\n",
                    result.functions, result.interpreted.size(), static_cast<double>(result.code_bytes) / 1048576.0,
                    static_cast<double>(result.file.size()) / 1048576.0, seconds, options.threads, static_cast<double>(usage.ru_maxrss) / 1024.0);
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
