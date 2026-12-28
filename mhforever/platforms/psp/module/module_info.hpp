#pragma once

// What a game module says about itself (docs/24-game-module.md): the one thing module and program share besides the headers of
// recompiled code. Part of the module's checksum (checksum.cmake); the loader's own side is in game_module.hpp and is not.

#include "mhf/psp/abi.hpp"

#include <cstddef>
#include <cstdint>

namespace mhf::psp::module {

// The module's one exported symbol, `mhf_game_module`. All but `programs` is read before any relocation is applied and
// before any of the module's code can run.
struct Info {
    char magic[8];          // kMagic
    char abi[65];           // checksum of what the code was made with (checksum.cmake)
    char system[15];        // kSystem: a module for another system has the same checksum
    char disc[24];          // "ULUS10391"
    char executable[68];    // SHA-256 of the executable.elf the code was made from, 64 hexadecimal digits
    std::uint32_t format;   // the number of that checksum in the game's module_formats.txt, for messages; 0: not listed
    std::uint32_t sizes[3]; // kSizes: another standard library lays them out differently
    const Program *const *(*programs)(std::size_t *count);
};
// The last character is the number of Info's own layout: change it with Info. Its symbol stays, so that an old module is
// known as one.
inline constexpr char kMagic[8] = {'M', 'H', 'F', 'G', 'A', 'M', 'E', '2'};
inline constexpr char kInfoSymbol[] = "mhf_game_module";
// Of what recompiled code reads inline. Not of Runtime: it knows that by its RuntimeHead alone (abi.hpp).
inline constexpr std::uint32_t kSizes[3] = {sizeof(Context), sizeof(psprecomp::GuestMemory), sizeof(Program)};
#if defined(__PROSPERO__) || defined(PS5)
inline constexpr char kSystem[15] = "ps5";
#else
inline constexpr char kSystem[15] = "linux";
#endif

} // namespace mhf::psp::module
