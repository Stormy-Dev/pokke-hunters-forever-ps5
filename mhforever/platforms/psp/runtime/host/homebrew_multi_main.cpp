// Runner that runs a recompiled homebrew program in several runtimes at once, each on its own threads, as split screen
// runs four consoles in one process: each must give what the program gives in a runtime of its own.
//
// usage: <runner> <program.elf> --memstick <dir> [--instances <n>]
// The program runs once alone, then <n> times side by side (2 by default), every run with an empty memory stick of its
// own under <dir>. Prints what the lone run wrote, then whether every other run wrote the same and ended the same way.

#include "mhf/psp/generated.hpp"
#include "mhf/psp/runtime.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef MHF_PROGRAM
#error "MHF_PROGRAM must name the recompiled program"
#endif
#define MHF_CONCAT2(a, b) a##b
#define MHF_CONCAT(a, b) MHF_CONCAT2(a, b)
#define MHF_STRINGIFY2(a) #a
#define MHF_STRINGIFY(a) MHF_STRINGIFY2(a)

namespace mhf::psp::generated {
const Program &MHF_CONCAT(MHF_PROGRAM, _program)();
}

namespace {

struct Result {
    int code = -1;
    std::string out;   // what the program wrote to stdout
    std::string error; // a runtime that could not run it
};

Result run_one(const char *elf, const std::filesystem::path &memstick) {
    Result result;
    std::mutex mutex;
    std::error_code ec;
    std::filesystem::remove_all(memstick, ec);
    std::filesystem::create_directories(memstick, ec);
    mhf::psp::RuntimeOptions options;
    options.memstick_root = memstick;
    options.console = [&](int fd, std::string_view text) {
        if (fd != 1) {
            std::fwrite(text.data(), 1, text.size(), stderr);
            return;
        }
        std::lock_guard lock(mutex);
        result.out.append(text);
    };
    try {
        mhf::psp::Runtime runtime{options};
        runtime.load_elf(elf);
        const auto &program = mhf::psp::generated::MHF_CONCAT(MHF_PROGRAM, _program)();
        result.code = runtime.run(program, std::string("ms0:/PSP/GAME/") + MHF_STRINGIFY(MHF_PROGRAM) + "/EBOOT.PBP");
    } catch (const std::exception &e) {
        result.error = e.what();
    }
    return result;
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <program.elf> --memstick <dir> [--instances <n>]\n", argv[0]);
        return 2;
    }
    std::filesystem::path root = "memstick-multi";
    int instances = 2;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--memstick") == 0 && i + 1 < argc) {
            root = argv[++i];
        } else if (std::strcmp(argv[i], "--instances") == 0 && i + 1 < argc) {
            instances = std::atoi(argv[++i]);
        } else {
            std::fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (instances < 1) instances = 1;

    const Result alone = run_one(argv[1], root / "alone");
    std::fwrite(alone.out.data(), 1, alone.out.size(), stdout);
    if (!alone.error.empty()) {
        std::fprintf(stderr, "error: %s\n", alone.error.c_str());
        return 1;
    }

    std::vector<Result> results(static_cast<std::size_t>(instances));
    std::vector<std::thread> threads;
    for (int k = 0; k < instances; ++k) {
        threads.emplace_back([&, k] {
            results[static_cast<std::size_t>(k)] = run_one(argv[1], root / ("instance" + std::to_string(k)));
        });
    }
    for (std::thread &t : threads) t.join();

    int differing = 0;
    for (int k = 0; k < instances; ++k) {
        const Result &r = results[static_cast<std::size_t>(k)];
        if (r.error.empty() && r.code == alone.code && r.out == alone.out) continue;
        ++differing;
        std::fprintf(stderr, "runtime %d of %d: exit code %d (alone: %d)%s%s\n--- its output:\n%s---\n", k + 1, instances,
                     r.code, alone.code, r.error.empty() ? "" : ", error: ", r.error.c_str(), r.out.c_str());
    }
    if (differing != 0) {
        std::printf("multi: %d of %d runtimes at once differ from one alone\n", differing, instances);
        return 1;
    }
    std::printf("multi: %d runtimes at once, each as one alone (exit code %d)\n", instances, alone.code);
    return 0;
}
