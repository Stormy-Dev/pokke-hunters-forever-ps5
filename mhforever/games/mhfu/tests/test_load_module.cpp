// Split screen: every player's thread asks for the game's code at the same moment (load_game_module). It is loaded once, all get the
// same programs, a damaged file is refused for all of them, and once it is mended the next one loads it. A process keeps its code
// until it ends, so every try is a process of its own.
#include "check.hpp"
#include "file.hpp"
#include "game_translation.hpp"
#include "module_programs.hpp"

#include "psprecomp/sha256.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <barrier>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace mhf::psp::generated {
std::span<const Program *const> mhfu_programs();
}

namespace fs = std::filesystem;
using namespace mhf;
using psp::module::Problem;

namespace {

constexpr std::size_t kPlayers = 4, kPrograms = 60;

struct Files {
    fs::path folder, executable, code;
    std::vector<char> bytes;
    void write(bool whole) const {
        std::ofstream(code, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size() - (whole ? 0u : 1u)));
    }
};

Files make_files() {
    Files f;
    f.folder = fs::temp_directory_path() / ("mhf_load_module_" + std::to_string(::getpid()));
    f.executable = f.folder / "executable.elf";
    f.code = f.folder / "game.code";
    fs::create_directories(f.folder);
    std::ofstream(f.executable, std::ios::binary) << "made up";
    std::vector<psp::direct::Code> programs(kPrograms);
    for (std::size_t i = 0; i < programs.size(); ++i) {
        programs[i].name = "program " + std::to_string(i);
        programs[i].enter_size = 1;
        programs[i].code = {0xC3, 0xC3};
        programs[i].functions = {{0x08804000u, 1u}};
        programs[i].overlay_id = static_cast<std::int32_t>(i);
    }
    f.bytes = psp::direct::write_file(programs, {mhfu::direct_version("ULUS10391"), "ULUS10391", psprecomp::sha256_file(f.executable), "one"});
    return f;
}

// All at once: what each was told, and the programs each then has.
void load_together(const Files &f, bool whole) {
    std::barrier start(static_cast<std::ptrdiff_t>(kPlayers));
    std::array<Problem, kPlayers> told{};
    std::array<std::span<const psp::Program *const>, kPlayers> programs{};
    std::array<std::size_t, kPlayers> read{};
    std::vector<std::thread> players;
    for (std::size_t k = 0; k < kPlayers; ++k) {
        players.emplace_back([&, k] {
            start.arrive_and_wait();
            told[k] = mhfu::load_game_module(f.code, f.executable).problem;
            if (told[k] != Problem::None) return;
            programs[k] = psp::generated::mhfu_programs();
            for (std::size_t i = 0; i < programs[k].size(); ++i) read[k] += programs[k][i]->overlay_id == static_cast<std::int32_t>(i) ? 1u : 0u;
        });
    }
    for (auto &t : players) t.join();
    for (std::size_t k = 0; k < kPlayers; ++k) {
        MHF_CHECK(told[k] == (whole ? Problem::None : Problem::Damaged));
        if (!whole) continue;
        MHF_CHECK(programs[k].data() == programs[0].data() && programs[k].size() == kPrograms);
        MHF_CHECK(read[k] == kPrograms);
    }
}

} // namespace

int main() {
    const Files f = make_files();
    for (int i = 0; i < 60; ++i) {
        const bool damaged_first = i % 4 == 3;
        f.write(!damaged_first);
        std::fflush(nullptr);
        const pid_t child = ::fork();
        if (child == 0) {
            if (damaged_first) {
                load_together(f, false);
                f.write(true);
            }
            load_together(f, true);
            load_together(f, true); // a player who joins later
            std::fflush(nullptr);
            ::_exit(test::failure_count() == 0 ? 0 : 1);
        }
        int status = 0;
        MHF_CHECK(child > 0 && ::waitpid(child, &status, 0) == child);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) std::printf("try %d: status %d\n", i, status);
        MHF_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    fs::remove_all(f.folder);
    return test::finish("mhfu_load_module");
}
