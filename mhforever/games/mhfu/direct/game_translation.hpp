#pragma once

// Recompiles the whole game in the program itself, into a file of direct code (docs/25-direct-code.md): what
// tools/prepare.py and a compiler do on a PC, for a system that has neither.

#include "programs.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace mhf::mhfu {

// What must be the same for a file of direct code to fit this program: a checksum over the translator, what it calls in the
// program, and that disc's region map. Empty for a disc without one.
[[nodiscard]] std::string_view direct_version(std::string_view disc);

struct TranslationInput {
    std::string disc;                              // "ULUS10391"
    std::vector<std::uint8_t> executable;          // the plain executable.elf
    std::string executable_sha256;                 // as sha256_file writes it
    std::string overlays_sha256;                   // of all of them (game_code.cpp); may be empty
    std::vector<psp::recomp::OverlayModule> overlays; // recomp::make_overlay(kProgramName, ...), in the order of DATA.BIN
};
inline constexpr char kProgramName[] = "mhfu";

struct TranslationOptions {
    unsigned threads = 1;
    const std::atomic<bool> *stop = nullptr;
    std::function<void(std::size_t done, std::size_t total)> progress; // from the calling thread; done only grows
};

struct Translation {
    std::vector<char> file; // direct/file.hpp; empty when it was stopped
    std::size_t functions = 0, code_bytes = 0;
    // Left to the interpreter: "<program> 0x<address>".
    std::vector<std::string> interpreted;
    std::vector<std::string> warnings;
};
// Throws std::runtime_error when the game's files are not what the region map says.
[[nodiscard]] Translation translate_game(TranslationInput input, const TranslationOptions &options);

} // namespace mhf::mhfu
