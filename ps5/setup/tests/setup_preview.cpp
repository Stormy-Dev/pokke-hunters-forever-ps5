// SPDX-License-Identifier: GPL-3.0-or-later
// Draws every page of the setup screen into pictures, to look at: setup_preview <out folder> <fonts folder> [<width> <height>
// [<iso> <executable.elf> [<part of a page's name>]]]. With a disc also the pages after decrypting with the game's pictures; those are the player's and
// never committed. Prints how long a frame takes.
#include "setup_demo.hpp"
#include "setup_draw.hpp"

#include "stb_image_write.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>

using namespace mhf::ps5;

int main(int argc, char **argv) {
    if (argc < 3) return std::fprintf(stderr, "setup_preview <out> <fonts> [<width> <height> [<iso> <executable.elf> [<part of a page's name>]]]\n"), 2;
    const std::filesystem::path out = argv[1];
    const int width = argc > 4 ? std::atoi(argv[3]) : 1920, height = argc > 4 ? std::atoi(argv[4]) : 1080;
    std::filesystem::create_directories(out);
    std::shared_ptr<const SetupArt> art;
    if (argc > 6) {
        std::string note;
        if (auto loaded = load_setup_art(argv[5], argv[6], note)) art = std::make_shared<const SetupArt>(std::move(*loaded));
        std::printf("the game's pictures: %s\n", note.c_str());
    }
    const std::string only = argc > 7 ? argv[7] : "";
    stbi_write_png_compression_level = 3;
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point since) { return std::chrono::duration<double, std::milli>(Clock::now() - since).count(); };
    for (const bool with_art : {false, true}) {
        if (with_art && !art) continue;
        for (const SetupLanguage language : {SetupLanguage::english, SetupLanguage::german, SetupLanguage::french, SetupLanguage::spanish, SetupLanguage::italian, SetupLanguage::portuguese, SetupLanguage::dutch, SetupLanguage::polish, SetupLanguage::russian}) {
            auto since = Clock::now();
            SetupRenderer renderer(width, height, argv[2]);
            std::printf("background %.0f ms\n", ms(since));
            if (with_art) renderer.set_art(art), renderer.settle();
            int number = 0;
            for (const SetupPage &page : setup_pages()) {
                ++number;
                if ((with_art && !page.decrypted) || page.name.find(only) == std::string::npos) continue;
                visit_setup_page(page, language, [&](SetupModel &model) {
                    const SetupView view = model.view();
                    const double at = 100.0 * number;
                    since = Clock::now();
                    renderer.draw(view, at);
                    const double fresh = ms(since);
                    since = Clock::now();
                    renderer.draw(view, at + 0.1);
                    const double fade = ms(since);
                    renderer.draw(view, at + 0.95);
                    since = Clock::now();
                    for (int i = 1; i <= 10; ++i) renderer.draw(view, at + 0.95 + i * 0.016);
                    const double frame = ms(since) / 10;
                    const auto &pixels = renderer.draw(view, at + 1.3);
                    char name[160];
                    std::snprintf(name, sizeof name, "%s%s-%02d-%s.png", with_art ? "disc-" : "", std::array{"en", "de", "fr", "es", "it", "pt", "nl", "pl", "ru"}[static_cast<std::size_t>(language)], number, page.name.c_str());
                    stbi_write_png((out / name).c_str(), width, height, 4, pixels.data(), width * 4);
                    std::printf("%-48s new %5.1f ms, fading %4.1f ms, frame %4.1f ms\n", name, fresh, fade, frame);
                    for (const std::string &s : renderer.overflows()) std::printf("    does not fit: %s\n", s.c_str());
                });
            }
        }
    }
    return 0;
}
