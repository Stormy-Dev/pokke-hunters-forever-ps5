// The way of a console from the player's own disc image to the game's code: MHF_TEST_ISO_<disc id> names an image, as for
// psp_console_setup_discs. Skipped without; never in CI.
#include "check.hpp"
#include "game_code.hpp"
#include "image.hpp"

#include "game_translation.hpp"
#include "mhf/psp/runtime.hpp"
#include "psprecomp/sha256.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace mhf::psp::setup;

int main() {
    int discs = 0;
    for (const auto &release : releases()) {
        const char *image = std::getenv(("MHF_TEST_ISO_" + release.disc_id).c_str());
        if (image == nullptr) continue;
        ++discs;
        const fs::path folder = fs::temp_directory_path() / ("mhf_game_code_" + release.disc_id);
        fs::remove_all(folder);
        fs::create_directories(folder);
        const fs::path executable = folder / "executable.elf", file = folder / "game.code";
        PreparedDisc disc;
        MHF_CHECK(!prepare_disc(image, disc));
        MHF_CHECK(!keep_executable(disc, executable));
        MHF_CHECK(!mhf::mhfu::game_code_ready(release.disc_id, file, executable));

        // Stopped while it works: no file, not even a part of one.
        std::atomic<bool> stop{false};
        Control control;
        control.stop = &stop;
        control.report = [&](const SetupProgress &p) { stop = stop || (p.step == SetupStep::translate && p.done > 20); };
        MHF_CHECK(mhf::mhfu::make_game_code(image, disc, executable, file, 4, control).code == SetupErrorCode::stopped);
        MHF_CHECK(std::distance(fs::directory_iterator(folder), fs::directory_iterator()) == 1);

        // Every step in its order, each from start to end.
        stop = false;
        std::vector<SetupStep> steps;
        SetupProgress last;
        control.report = [&](const SetupProgress &p) {
            if (steps.empty() || steps.back() != p.step) {
                if (!steps.empty()) MHF_CHECK(last.done == last.total);
                steps.push_back(p.step);
            } else {
                MHF_CHECK(p.done >= last.done);
            }
            last = p;
        };
        MHF_CHECK(!mhf::mhfu::make_game_code(image, disc, executable, file, 4, control));
        MHF_CHECK(steps == mhf::mhfu::game_code_steps());
        MHF_CHECK(mhf::mhfu::game_code_ready(release.disc_id, file, executable));
        MHF_CHECK(!mhf::mhfu::game_code_ready("ULJM05500", file, executable));
        MHF_CHECK(!mhf::mhfu::game_code_ready(release.disc_id, file, file)); // another executable

        // The same disc again: the file stays, only the overlays are read. One word of their data changed (jump tables are data):
        // the executable is the same, the code is not to be used.
        const auto bytes_of = [&] {
            std::ifstream in(file, std::ios::binary);
            return std::vector<char>{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        };
        const auto original = bytes_of();
        steps.clear();
        MHF_CHECK(!mhf::mhfu::make_game_code(image, disc, executable, file, 4, control));
        MHF_CHECK(steps == std::vector<SetupStep>{SetupStep::extract} && bytes_of() == original);
        const auto changed = [&](const mhf::mhfu::OverlaySink &sink) {
            bool first = true;
            return extract_disc(image, disc, [&](mhf::mhfu::ExtractedOverlay &&o) {
                if (first && o.header.data_size >= 4) o.bytes[mhf::mhfu::OverlayHeader::kSize + o.header.text_size] ^= 1u, first = false;
                return sink(std::move(o));
            }, control);
        };
        steps.clear();
        MHF_CHECK(!mhf::mhfu::make_game_code_from(changed, disc, executable, file, 4, control));
        MHF_CHECK(steps == mhf::mhfu::game_code_steps() && bytes_of() != original);
        MHF_CHECK(!mhf::mhfu::make_game_code(image, disc, executable, file, 4, control));
        MHF_CHECK(bytes_of() == original);

        std::ifstream in(file, std::ios::binary);
        std::vector<char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        const std::string sum = psprecomp::sha256_file(executable);
        mhf::psp::direct::Image code;
        const auto r = code.load(bytes, {mhf::mhfu::direct_version(release.disc_id), release.disc_id, sum}, mhf::psp::RuntimeOptions{}.ram_size);
        MHF_CHECK(r);
        MHF_CHECK(code.programs().size() == 299);
        fs::remove_all(folder);
    }
    if (discs == 0) {
        std::printf("no disc image given\n");
        return 77;
    }
    return mhf::test::finish("mhfu_game_code");
}
