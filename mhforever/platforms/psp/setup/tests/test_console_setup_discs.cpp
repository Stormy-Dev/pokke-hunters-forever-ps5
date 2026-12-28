// The whole way from the player's own disc image to the executable and the overlays, against the numbers of the PC's
// tools. requires_game_data: MHF_TEST_ISO_ULUS10391 and MHF_TEST_ISO_ULES01213 name the images; nothing of them is kept.
// MHF_TEST_OVERLAYS_<disc id>: a folder mhfu_extract_overlays wrote, compared byte for byte.

#include "check.hpp"
#include "disc.hpp"
#include "files.hpp"

#include "psprecomp/sha256.hpp"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

using namespace mhf::psp::setup;
namespace fs = std::filesystem;

int main() {
    bool any = false;
    const struct {
        const char *id, *sha256;
    } discs[] = {{"ULUS10391", "106f796cb72e5c092a70c0a505839b5a55205c9ccb1cdd54db231f76e2a5b12e"},
                 {"ULES01213", "64937c521286fc8423076e644089881c5fe051bed2565e5061dda8aec0b45e10"}};
    for (const auto &disc : discs) {
        const char *iso = std::getenv((std::string("MHF_TEST_ISO_") + disc.id).c_str());
        if (iso == nullptr) continue;
        any = true;
        const auto started = std::chrono::steady_clock::now();
        const auto ms = [&] { return static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()); };
        PreparedDisc prepared;
        const SetupError error = prepare_disc(iso, prepared);
        MHF_CHECK(!error);
        if (error) continue;
        const long executable_ms = ms();
        MHF_CHECK(prepared.release->disc_id == disc.id);
        const fs::path file = fs::temp_directory_path() / (std::string("mhf_setup_") + disc.id + ".elf");
        MHF_CHECK(!keep_executable(prepared, file) && psprecomp::sha256_file(file) == disc.sha256);
        fs::remove(file);

        const char *compare = std::getenv((std::string("MHF_TEST_OVERLAYS_") + disc.id).c_str());
        std::size_t count = 0, bytes = 0, largest = 0, different = 0;
        const long before = ms();
        const SetupError extracted = extract_disc(iso, prepared, [&](mhf::mhfu::ExtractedOverlay &&o) {
            ++count;
            bytes += o.bytes.size();
            largest = std::max(largest, o.bytes.size());
            if (compare != nullptr) {
                std::ifstream in(fs::path(compare) / o.header.name, std::ios::binary);
                const std::vector<std::uint8_t> there{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
                if (there != o.bytes) ++different;
            }
            return true;
        });
        MHF_CHECK(!extracted && count == 298 && different == 0);
        std::printf("%s: executable %ld ms, %zu overlays %ld ms, %zu bytes, the largest %zu%s\n", disc.id, executable_ms, count, ms() - before,
                    bytes, largest, compare != nullptr ? ", compared" : "");
    }
    if (!any) {
        std::printf("console_setup_discs: skipped, no disc image given (MHF_TEST_ISO_<disc id>)\n");
        return 77;
    }
    return mhf::test::finish("console_setup_discs");
}
