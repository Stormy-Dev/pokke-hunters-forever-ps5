#pragma once

// The stable interface between recompiled code and the runtime (docs/04-recompiler.md §5).
//
// Generated sources include only this header (through generated.hpp), never runtime.hpp, so that changing the
// runtime does not force recompiling a million lines of generated code. Keep it small and change it rarely: every
// change here rebuilds every recompiled game.

#include "psprecomp/allegrex_context.hpp"
#include "psprecomp/guest_memory.hpp"

#include <atomic>
#include <cstdint>
#include <span>

namespace mhf::psp {

using Context = psprecomp::AllegrexContext;
class Runtime;
class Kernel;
class CodeMods;

using GuestFunction = void (*)(Runtime &, Context &);
using HleHandler = void (*)(Runtime &, Context &);
// Host code run on entry to a hooked guest function (the guest function then runs normally).
using HookFunction = void (*)(Runtime &, Context &);

struct HleFunction {
    const char *library;
    std::uint32_t nid;
    const char *name;
    HleHandler handler;
};

struct FunctionEntry {
    std::uint32_t address;
    GuestFunction function;
};

// One imported function of a recompiled program. `hle` is resolved on first use.
struct ImportEntry {
    const char *library;
    std::uint32_t nid;
    std::uint32_t stub;
    const HleFunction *hle;
};

// Everything the generated code of one module provides. Overlays (overlay_id >= 0) share address ranges with other
// overlays; the runtime dispatches into the one that is active in its region (docs/04-recompiler.md §4.4).
// A region map's call patch in a recompiled program (docs/04-recompiler.md section 6): the host hook registered under
// `name` runs before the instruction at `address`. Recompiled code calls it itself; the interpreter looks it up here, for a
// function that runs there because the game rewrote its code (region map [guards]).
struct CallPatchEntry {
    std::uint32_t address;
    const char *name;
};

// A stretch of a function's body, first to last instruction, that is not between its entry and the next function's: a
// block two functions share is in both (docs/04-recompiler.md section 3).
struct FunctionReach {
    std::uint32_t entry;
    std::uint32_t first;
    std::uint32_t last;
};

struct Program {
    const char *name;
    std::uint32_t entry;
    std::uint32_t gp;
    std::span<const FunctionEntry> functions;
    std::span<ImportEntry> imports;
    std::uint32_t code_start{};
    std::uint32_t code_end{};
    std::int32_t overlay_id{-1};
    std::span<const CallPatchEntry> call_patches{}; // sorted by address
    std::span<const FunctionReach> reach{};
};

// All that generated code reads of a runtime itself, at its very start (runtime.hpp makes sure). The rest of Runtime it does
// not know, so changing that neither rebuilds it nor makes a player's game module (docs/24-game-module.md) an old one.
struct RuntimeHead {
    // Set (from any host thread) when an interrupt may be due: the vblank ticker, a finished display list.
    std::atomic<bool> interrupt_pending_{false};
};

// Calls made by generated code (implemented in runtime.cpp).
namespace abi {
[[nodiscard]] psprecomp::GuestMemory &memory(Runtime &rt) noexcept;
void call(Runtime &rt, Context &ctx, std::uint32_t address);   // indirect call; returns when the callee returns
void jump(Runtime &rt, Context &ctx, std::uint32_t address);   // indirect tail transfer
[[noreturn]] void unsupported(Runtime &rt, std::uint32_t pc, std::uint32_t word, const char *reason);
[[noreturn]] void arithmetic_overflow(Runtime &rt, std::uint32_t pc, std::uint32_t word);
[[nodiscard]] HookFunction find_hook(Runtime &rt, const char *name);
// A Skip patch's hook (region map [patches], at a function's entry): runs it; true when it called skip_call, and the
// function then returns at once.
[[nodiscard]] bool hook_skips(Runtime &rt, Context &ctx, HookFunction hook);
void skip_call(Runtime &rt); // from a Skip patch's hook: the function it is at returns without running
[[nodiscard]] bool patch_enabled(Runtime &rt, const char *name); // instruction patch switch (region map [patches])
// Runs the function at `entry` in the interpreter: its code was rewritten at run time (region map [guards]).
void interpret(Runtime &rt, Context &ctx, std::uint32_t entry);
// Mods that change the game's code are on (runtime/src/code_mods.hpp). Every function asks on entry, and run_changed runs
// it in the interpreter and returns true when a mod changed it.
// (Atomic: in split screen a player's runtime may set it while the others' run. On x86 and ARM reading it costs as a bool's.)
extern std::atomic<bool> code_mods;
[[nodiscard]] bool run_changed(Runtime &rt, Context &ctx, std::uint32_t entry);
void call_import(Runtime &rt, Context &ctx, ImportEntry &import);

// Generated code checks the runtime's flag on every backward branch, inline, so a busy-waiting guest loop still sees its
// interrupts, as on the real CPU.
void service_interrupts(Runtime &rt);
inline void poll_interrupts(Runtime &rt) {
    if (reinterpret_cast<const RuntimeHead &>(rt).interrupt_pending_.load(std::memory_order_relaxed)) [[unlikely]] service_interrupts(rt);
}
// Blocks the calling (guest) thread until an interrupt may be due, instead of spinning on poll_interrupts: for a guest
// busy wait whose condition only an interrupt can change. The ticker raises the flag every few milliseconds.
void wait_for_interrupt(Runtime &rt);
} // namespace abi

} // namespace mhf::psp
