#pragma once

// Recompiled code as machine code (docs/25-direct-code.md): what the translator makes (translate.hpp) and the loader runs
// (image.hpp). x86-64, System V calling convention: Linux and the PS5. The code is one block that runs at any address: it
// calls the program only through a table the loader fills, so no address of the program is ever in a file.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mhf::psp::direct {

// What the code calls in the program (helpers.cpp), by its place in the table.
enum class Helper : std::uint32_t {
    Enter, // from the program into the code: the runtime's memory
    Execute, Call, Jump, CallImport, Interpret, RunChanged, ServiceInterrupts, Unsupported, Overflow, Hook, Skip, PatchEnabled,
    MulSpecial, Barrier,
    Load8, Load8Signed, Load16, Load16Signed, Load32, Store8, Store16, Store32,
    Count
};

// What Helper::Jump found, in edx: it ran it itself, or where to go is in rax, inside this program's code or a GuestFunction.
enum class JumpKind : std::uint32_t { Done, Inside, Function };

// The start of the table; Helper::Count addresses follow. The code reads it at these offsets.
struct TableHead {
    // An access of 1, 2, 4 or 16 bytes at an offset into RAM below these is within it.
    std::uint32_t load_limits[4];
    std::uint32_t store_limits[4];
    const void *code_mods; // abi::code_mods
    void *image;           // for the helpers
};
inline constexpr std::uint32_t kLoadLimits = offsetof(TableHead, load_limits);
inline constexpr std::uint32_t kStoreLimits = offsetof(TableHead, store_limits);
inline constexpr std::uint32_t kCodeMods = offsetof(TableHead, code_mods);
inline constexpr std::uint32_t kHelpers = sizeof(TableHead);
inline constexpr std::uint32_t kTableSpace = 16384; // the table lies this far before the code: a page of its own on every system

// Every function has a frame of this size, so one unwind record is right for all of them.
inline constexpr std::uint32_t kFrame = 24;
inline constexpr std::uint32_t kEnterFrame = 64; // of the way in (Code::enter_size bytes at the start), return address included

struct FunctionAt {
    std::uint32_t address; // in the game
    std::uint32_t offset;  // in the code: callable as a GuestFunction
};
struct Import {
    std::string library;
    std::uint32_t nid, stub;
};
struct CallPatch {
    std::uint32_t address, name;
};
struct Reach {
    std::uint32_t entry, first, last;
};
// One program: the executable or an overlay. Each stands by itself, so each can be a file of its own.
struct Code {
    std::vector<std::uint8_t> code;
    std::uint32_t enter_size{};
    std::vector<std::uint32_t> words;       // instructions run by Helper::Execute, by number
    std::vector<std::string> names;         // hooks, patches and reasons, by number
    std::vector<std::uint32_t> interpreted; // functions left to the interpreter: data read as code, or nothing the translator knows
    std::string name;
    std::uint32_t entry{}, gp{}, code_start{}, code_end{};
    std::int32_t overlay_id{-1};
    std::vector<Import> imports;
    std::vector<FunctionAt> functions; // by address, the import stubs among them
    std::vector<CallPatch> call_patches;
    std::vector<Reach> reach;
};

} // namespace mhf::psp::direct
