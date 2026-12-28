#include "game_code.hpp"

#include "code_file.hpp"
#include "files.hpp"
#include "game_translation.hpp"
#include "hash.hpp"

#include "psprecomp/sha256.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <new>
#include <string>
#include <utility>

namespace mhf::mhfu {

using psp::setup::SetupError;
using psp::setup::SetupErrorCode;
using psp::setup::SetupStep;

std::vector<SetupStep> game_code_steps() { return {SetupStep::extract, SetupStep::analyse, SetupStep::translate, SetupStep::write}; }

bool game_code_ready(std::string_view disc_id, const std::filesystem::path &file, const std::filesystem::path &executable) {
    const auto look = look_at_code_file(disc_id, file, executable);
    return look.direct && look.result;
}

SetupError make_game_code(const std::filesystem::path &image, const psp::setup::PreparedDisc &disc, const std::filesystem::path &executable,
                          const std::filesystem::path &file, unsigned threads, const psp::setup::Control &control) {
    return make_game_code_from([&](const OverlaySink &sink) { return psp::setup::extract_disc(image, disc, sink, control); }, disc, executable, file, threads, control);
}

SetupError make_game_code_from(const OverlaySource &source, const psp::setup::PreparedDisc &disc, const std::filesystem::path &executable,
                          const std::filesystem::path &file, unsigned threads, const psp::setup::Control &control) {
    const auto failed = [](const char *what) {
        return SetupError{SetupErrorCode::translate_failed, what, "Restart the app and try again. If it happens again, please report it."};
    };
    if (disc.release == nullptr) return failed("There is no checked disc.");
    try {
        TranslationInput input;
        input.disc = disc.release->disc_id;
        input.executable = disc.executable;
        input.executable_sha256 = psprecomp::sha256_file(executable);
        launcher::Sha256 sum;
        if (SetupError error = source([&](ExtractedOverlay &&o) {
                const std::uint32_t head[] = {o.file_id, static_cast<std::uint32_t>(o.bytes.size())};
                sum.update(head, sizeof head);
                sum.update(o.bytes.data(), o.bytes.size());
                input.overlays.push_back(psp::recomp::make_overlay(kProgramName, o.header.name, o.header.load_address, o.header.text_size, o.header.data_size, std::move(o.bytes)));
                return true;
            })) return error;
        const auto digest = sum.finish();
        input.overlays_sha256 = launcher::to_hex(digest.data(), digest.size());
        if (const auto there = look_at_code_file(input.disc, file, executable); there.direct && there.result && there.overlays == input.overlays_sha256) return {};
        forget_code_file();

        // The first two rounds find the functions, the third writes them (recomp::emit_programs).
        const std::size_t finding = 2 * (input.overlays.size() + 1);
        TranslationOptions options;
        options.threads = std::clamp(threads, 1u, 8u);
        options.stop = control.stop;
        options.progress = [&](std::size_t done, std::size_t total) {
            if (done <= finding) control.tell(SetupStep::analyse, done, finding);
            else control.tell(SetupStep::translate, done - finding, total - finding);
        };
        const Translation made = translate_game(std::move(input), options);
        if (control.stopped() || made.file.empty()) return psp::setup::stopped_error();
        for (const auto &w : made.warnings) std::fprintf(stderr, "[direct] warning: %s\n", w.c_str());
        std::fprintf(stderr, "[direct] %zu functions, %zu left to the interpreter\n", made.functions, made.interpreted.size());
        for (const auto &f : made.interpreted) std::fprintf(stderr, "[direct] interpreted: %s\n", f.c_str());

        control.tell(SetupStep::write, 0, made.file.size());
        if (SetupError error = psp::setup::check_space(file.parent_path(), made.file.size())) return error;
        if (SetupError error = psp::setup::write_whole(file, {reinterpret_cast<const std::uint8_t *>(made.file.data()), made.file.size()})) return error;
        control.tell(SetupStep::write, made.file.size(), made.file.size());
        return {};
    } catch (const std::bad_alloc &) {
        return failed("There is not enough free memory to prepare the game.");
    } catch (const std::exception &e) {
        std::fprintf(stderr, "[direct] error: %s\n", e.what());
        return failed("The game's code could not be prepared.");
    }
}

} // namespace mhf::mhfu
