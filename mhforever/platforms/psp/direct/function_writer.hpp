#pragma once

// One guest function as x86-64 code. Mirrors FunctionWriter in recomp/emitter.cpp step by step: keep the two in sync.

#include "format.hpp"

#include "analysis.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace mhf::psp::direct {

struct Fixup {
    enum class Kind : std::uint8_t { Function, Stub, Word, Name };
    std::uint32_t at;    // of four bytes in the code: a distance for the first two, else a number
    Kind kind;
    std::uint32_t value; // a guest address, a Helper, or the number in words or names below
};

struct FunctionCode {
    std::vector<std::uint8_t> code;
    std::vector<Fixup> fixups;
    std::vector<std::uint32_t> words;
    std::vector<std::string> names;
    bool interpreted{};
};

[[nodiscard]] FunctionCode write_function(const recomp::ProgramInput &input, const recomp::Analysis &analysis,
                                          const recomp::Function &function);

} // namespace mhf::psp::direct
