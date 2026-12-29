// The late-picture diagnosis (MHF_LATE_FLIPS): a late flip is told two seconds after it, with what each thread did in it, and
// flips in time are not told.
#include "check.hpp"
#include "mhf/psp/late_flips.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using mhf::psp::gpu::LateFlips;

int main() {
#ifdef _WIN32
    _putenv_s("MHF_LATE_FLIPS", "1");
#else
    setenv("MHF_LATE_FLIPS", "1", 1);
#endif
    const char *path = "late_flips.log";
    MHF_CHECK(std::freopen(path, "w", stderr) != nullptr);
    LateFlips late;
    std::uint64_t now = 1'000'000;
    for (int i = 0; i < 200; ++i) {
        const bool slow = i == 100; // one flip 57 ms after the one before, its overlay and one texture in it
        now += slow ? 57'000u : 33'000u;
        if (slow) {
            LateFlips::add(LateFlips::kOverlay, std::chrono::milliseconds(12));
            LateFlips::screen(true, 255);
            LateFlips::screen(false, 128);
            LateFlips::turning(1, true);
        }
        late.flip("[p2]", now, now / 10u, "vblank", "an object with a name longer than what is kept", 4000, slow ? "delay 25.0 (1) at 08804000" : "");
        if (i == 159) std::fprintf(stderr, "flip 159\n"); // not told before then: the printing must not follow the late flip
        std::thread([&] { // the drawing thread's steps are its own
            if (slow) LateFlips::add(LateFlips::kTextures, std::chrono::milliseconds(3));
            late.present(now / 20u);
        }).join();
    }
    std::fflush(stderr);
    std::string text;
    std::FILE *f = std::fopen(path, "r");
    MHF_CHECK(f != nullptr);
    for (int c; (c = std::fgetc(f)) != EOF;) text += static_cast<char>(c);
    std::fclose(f);
    const std::size_t at = text.find("[late] [p2] t=4.357 s, gap 57.0 ms");
    MHF_CHECK(at != std::string::npos);
    const std::string line = text.substr(at, text.find('\n', at) - at);
    MHF_CHECK(line.find("fade 128, turning;") != std::string::npos);
    MHF_CHECK(LateFlips::turning(1) && !LateFlips::turning(0) && !LateFlips::turning(4));
    MHF_CHECK(line.find("overlay 12.0 (1)") != std::string::npos);
    MHF_CHECK(line.find("textures 3.0 (1)") != std::string::npos);
    MHF_CHECK(line.find("longest wait 4.0 (vblank") != std::string::npos);
    MHF_CHECK(line.find("its thread waited: delay 25.0 (1) at 08804000") != std::string::npos);
    MHF_CHECK(text.find("[late]", at + 1) == std::string::npos); // that one only
    return mhf::test::finish("psp_late_flips");
}
