#pragma once

// Translates an analyzed program into machine code (format.hpp), in the program itself: no compiler, no process, no files.

#include "format.hpp"

#include "analysis.hpp"
#include "emitter.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace mhf::psp::direct {

struct TranslateOptions {
    unsigned threads = 1;
    const std::atomic<bool> *cancel = nullptr;
    std::function<void(std::size_t done)> progress; // functions of this program done so far; from any of the threads
};

// One program: the executable or one overlay. Its input's memory must hold the program's bytes. Nothing when it was cancelled.
[[nodiscard]] std::optional<Code> translate(const recomp::ProgramInput &input, const recomp::Analysis &analysis,
                                            const recomp::EmitOptions &program, const TranslateOptions &options);

// What a file of such code says about itself, compared before any of it is used.
struct Identity {
    std::string_view version;    // checksum of what the code was made with; the program's own
    std::string_view disc;       // "ULUS10391"
    std::string_view executable; // SHA-256 of the executable.elf, 64 hexadecimal digits
    std::string_view overlays{}; // the same over the overlays
};

} // namespace mhf::psp::direct
