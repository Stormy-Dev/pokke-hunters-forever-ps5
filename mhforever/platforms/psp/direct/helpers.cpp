#include "helpers.hpp"

#include "interpreter.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>

// The code passes four arguments whatever a helper takes: the runtime, the context, a number, the table; Unsupported and Overflow
// get the instruction and a name after them. The memory helpers get the memory, the address and the value.

namespace mhf::psp::direct {
namespace {

using psprecomp::GuestMemory;

Loaded &loaded(const TableHead *t) { return *static_cast<Loaded *>(t->image); }

struct Memory { // in rax and rdx
    GuestMemory *memory;
    std::uint8_t *ram;
};
Memory enter(Runtime *rt) {
    GuestMemory &m = abi::memory(*rt);
    return {&m, m.raw_pointer(GuestMemory::kPhysicalBase, 4)};
}
void execute(Runtime *rt, Context *ctx, std::uint32_t number, const TableHead *t) {
    interpret_instruction(*rt, *ctx, loaded(t).instructions[number]);
}
void call(Runtime *rt, Context *ctx, std::uint32_t address, const TableHead *) { abi::call(*rt, *ctx, address); }
struct Next { // in rax and rdx
    const void *to;
    std::uint64_t kind;
};
// As abi::jump, but what is recompiled is left to the code (write_jump in translate.cpp).
Next jump(Runtime *rt, Context *ctx, std::uint32_t address, const TableHead *t) {
    const GuestFunction f = rt->lookup(address & 0x3FFFFFFFu);
    if (f == nullptr) {
        abi::jump(*rt, *ctx, address);
        return {nullptr, static_cast<std::uint64_t>(JumpKind::Done)};
    }
    const auto *at = reinterpret_cast<const std::uint8_t *>(f);
    const Loaded &l = loaded(t);
    if (at >= l.start && at < l.end && at[0] == 0x48) { // lea rax, [function]; an import's begins with 0xBA (translate.cpp)
        std::int32_t distance = 0;
        std::memcpy(&distance, at + 3, 4);
        return {at + 7 + distance, static_cast<std::uint64_t>(JumpKind::Inside)};
    }
    return {at, static_cast<std::uint64_t>(JumpKind::Function)};
}
void call_import(Runtime *rt, Context *ctx, std::uint32_t number, const TableHead *t) {
    abi::call_import(*rt, *ctx, loaded(t).imports[number]);
}
void interpret(Runtime *rt, Context *ctx, std::uint32_t entry, const TableHead *) { abi::interpret(*rt, *ctx, entry); }
bool run_changed(Runtime *rt, Context *ctx, std::uint32_t entry, const TableHead *) { return abi::run_changed(*rt, *ctx, entry); }
void service_interrupts(Runtime *rt) { abi::service_interrupts(*rt); }
void unsupported(Runtime *rt, Context *, std::uint32_t pc, const TableHead *t, std::uint32_t word, std::uint32_t name) {
    abi::unsupported(*rt, pc, word, loaded(t).code.names[name].c_str());
}
void overflow(Runtime *rt, Context *, std::uint32_t pc, const TableHead *, std::uint32_t word) { abi::arithmetic_overflow(*rt, pc, word); }

HookFunction find(Runtime &rt, Loaded &l, std::uint32_t name) {
    auto &named = l.hooks[name];
    if (!named.known.load(std::memory_order_acquire)) {
        named.hook.store(abi::find_hook(rt, l.code.names[name].c_str()), std::memory_order_relaxed);
        named.known.store(true, std::memory_order_release);
    }
    return named.hook.load(std::memory_order_relaxed);
}
void hook(Runtime *rt, Context *ctx, std::uint32_t name, const TableHead *t) {
    if (const HookFunction f = find(*rt, loaded(t), name)) f(*rt, *ctx);
}
bool skip(Runtime *rt, Context *ctx, std::uint32_t name, const TableHead *t) {
    const HookFunction f = find(*rt, loaded(t), name);
    return f != nullptr && abi::hook_skips(*rt, *ctx, f);
}
bool patch_enabled(Runtime *rt, Context *, std::uint32_t name, const TableHead *t) {
    auto &named = loaded(t).patches[name];
    if (!named.known.load(std::memory_order_acquire)) {
        named.enabled.store(abi::patch_enabled(*rt, loaded(t).code.names[name].c_str()), std::memory_order_relaxed);
        named.known.store(true, std::memory_order_release);
    }
    return named.enabled.load(std::memory_order_relaxed);
}
// mul.s whose product is no number, as recomp/instruction_emitter.cpp has it.
void mul_special(Runtime *, Context *ctx, std::uint32_t word) {
    const float fs = ctx->fpr[(word >> 11u) & 31u], ft = ctx->fpr[(word >> 16u) & 31u];
    const std::uint32_t fd = (word >> 6u) & 31u;
    if ((std::isinf(fs) && ft == 0.0f) || (std::isinf(ft) && fs == 0.0f)) ctx->set_fpr_bits(fd, 0x7FC00000u);
    else ctx->fpr[fd] = fs * ft;
}
void barrier(Runtime *rt) { abi::memory(*rt).memory_barrier(); }

std::uint32_t load8(const GuestMemory *m, std::uint32_t a) { return m->aot_load8(a); }
std::uint32_t load8_signed(const GuestMemory *m, std::uint32_t a) { return static_cast<std::uint32_t>(static_cast<std::int8_t>(m->aot_load8(a))); }
std::uint32_t load16(const GuestMemory *m, std::uint32_t a) { return m->aot_load16(a); }
std::uint32_t load16_signed(const GuestMemory *m, std::uint32_t a) { return static_cast<std::uint32_t>(static_cast<std::int16_t>(m->aot_load16(a))); }
std::uint32_t load32(const GuestMemory *m, std::uint32_t a) { return m->aot_load32(a); }
void store8(GuestMemory *m, std::uint32_t a, std::uint32_t v) { m->aot_store8(a, static_cast<std::uint8_t>(v)); }
void store16(GuestMemory *m, std::uint32_t a, std::uint32_t v) { m->aot_store16(a, static_cast<std::uint16_t>(v)); }
void store32(GuestMemory *m, std::uint32_t a, std::uint32_t v) { m->aot_store32(a, v); }

} // namespace

void fill_helpers(const void **table) noexcept {
    const auto set = [&](Helper h, auto *function) { table[static_cast<std::size_t>(h)] = reinterpret_cast<const void *>(function); };
    set(Helper::Enter, &enter);
    set(Helper::Execute, &execute);
    set(Helper::Call, &call);
    set(Helper::Jump, &jump);
    set(Helper::CallImport, &call_import);
    set(Helper::Interpret, &interpret);
    set(Helper::RunChanged, &run_changed);
    set(Helper::ServiceInterrupts, &service_interrupts);
    set(Helper::Unsupported, &unsupported);
    set(Helper::Overflow, &overflow);
    set(Helper::Hook, &hook);
    set(Helper::Skip, &skip);
    set(Helper::PatchEnabled, &patch_enabled);
    set(Helper::MulSpecial, &mul_special);
    set(Helper::Barrier, &barrier);
    set(Helper::Load8, &load8);
    set(Helper::Load8Signed, &load8_signed);
    set(Helper::Load16, &load16);
    set(Helper::Load16Signed, &load16_signed);
    set(Helper::Load32, &load32);
    set(Helper::Store8, &store8);
    set(Helper::Store16, &store16);
    set(Helper::Store32, &store32);
}

bool watches_writes() noexcept { return std::getenv("PSPRECOMP_WATCH_WRITE") != nullptr; } // as GuestMemory's constructor asks

} // namespace mhf::psp::direct
