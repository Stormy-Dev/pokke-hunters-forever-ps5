// "Recompiled" code for test_game_module.cpp, written as the generator writes it. No game data.
#include "mhf/psp/generated.hpp"

#include <array>

namespace mhf::psp::generated {
namespace {

ImportEntry kImports[] = {{"TestLibrary", 1u, 0x08804100u, nullptr}};

// Its destructor must run when an exception passes through the function.
struct Leaves {
    Context &ctx;
    ~Leaves() { ctx.gpr[3] += 1; }
};

void adds(Runtime &rt, Context &ctx) {
    if (abi::code_mods) [[unlikely]] { if (abi::run_changed(rt, ctx, 0x08804000u)) return; }
    { static const HookFunction hook = abi::find_hook(rt, "test_hook"); if (hook != nullptr) hook(rt, ctx); }
    psprecomp::GuestMemory &mem = abi::memory(rt);
    mem.aot_store32(0x08900000u, ctx.gpr[4] + ctx.gpr[5]);
    ctx.gpr[2] = mem.aot_load32(0x08900000u);
}
void imports(Runtime &rt, Context &ctx) {
    const Leaves leaves{ctx};
    abi::call_import(rt, ctx, kImports[0]);
}
void outside(Runtime &rt, Context &ctx) {
    const Leaves leaves{ctx};
    ctx.gpr[2] = abi::memory(rt).aot_load32(0x00000010u); // no such memory: the runtime throws
}
void calls(Runtime &rt, Context &ctx) { abi::call(rt, ctx, 0x08804010u); }

constexpr std::array<FunctionEntry, 4> kFunctions{{{0x08804000u, adds}, {0x08804010u, imports}, {0x08804020u, outside}, {0x08804030u, calls}}};
const Program kProgram{"mini", 0x08804000u, 0, kFunctions, kImports, 0x08804000u, 0x08804040u};

} // namespace

std::span<const Program *const> mini_programs() {
    static const Program *const programs[] = {&kProgram};
    return programs;
}
} // namespace mhf::psp::generated
