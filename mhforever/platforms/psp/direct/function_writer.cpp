#include "function_writer.hpp"

#include "instruction_emitter.hpp"

#include "psprecomp/allegrex_context.hpp"
#include "psprecomp/decoder.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

// Registers while the code runs: rbx the context + 128 (so that most of it is in reach of a short offset), r12 the runtime,
// r13 the guest's RAM, r14 the GuestMemory, r15 the table (format.hpp). Guest registers live in the context, never in the
// host's between two instructions: whatever runs next (a hook, an interrupt, the interpreter) finds them there.

namespace mhf::psp::direct {
namespace {

using psprecomp::DecodedInstruction;
using K = psprecomp::OpcodeKind;
using Ctx = psprecomp::AllegrexContext;
using recomp::InstructionPatch;

enum Register : std::uint8_t { eax, ecx, edx };
enum Condition : std::uint8_t { kOverflow = 0, kBelow = 2, kNotBelow = 3, kEqual = 4, kNotEqual = 5, kNotAbove = 6, kParity = 10,
                                kNotParity = 11, kLess = 12, kNotLess = 13, kNotGreater = 14, kGreater = 15 };
Condition opposite(Condition c) { return static_cast<Condition>(c ^ 1); }

constexpr std::int32_t kBias = 128;
std::int32_t gpr(std::uint32_t i) { return static_cast<std::int32_t>(offsetof(Ctx, gpr) + i * 4u) - kBias; }
std::int32_t fpr(std::uint32_t i) { return static_cast<std::int32_t>(offsetof(Ctx, fpr) + i * 4u) - kBias; }
std::int32_t lane(std::size_t i) { return static_cast<std::int32_t>(offsetof(Ctx, vfpu) + i * 4u) - kBias; }
std::int32_t control(std::uint32_t i) { return static_cast<std::int32_t>(offsetof(Ctx, vfpu_ctrl) + i * 4u) - kBias; }
constexpr std::int32_t kHi = offsetof(Ctx, hi) - kBias, kLo = offsetof(Ctx, lo) - kBias, kFcr31 = offsetof(Ctx, fcr31) - kBias;
constexpr std::uint32_t kFpuCondition = 1u << 23u;

bool is_likely(K k) {
    return k == K::Beql || k == K::Bnel || k == K::Blezl || k == K::Bgtzl || k == K::Bltzl || k == K::Bgezl || k == K::Bltzall ||
           k == K::Bgezall || k == K::Bc1fl || k == K::Bc1tl || k == K::Bvfl || k == K::Bvtl;
}
bool is_link_branch(K k) { return k == K::Bltzal || k == K::Bgezal || k == K::Bltzall || k == K::Bgezall; }

struct TooManyUnknown {}; // data read as code

class Writer {
public:
    Writer(const recomp::ProgramInput &input, const recomp::Analysis &analysis, const recomp::Function &function)
        : input_(input), analysis_(analysis), function_(function) {}

    FunctionCode write() {
        bytes({0x48, 0x83, 0xEC, kFrame}); // sub rsp, kFrame
        if (const auto hook = input_.hooks.find(function_.entry); hook != input_.hooks.end()) call_named(Helper::Hook, hook->second);
        if (const auto *patch = patch_at(function_.entry); patch != nullptr && patch->kind == InstructionPatch::Kind::Skip) {
            call_named(Helper::Skip, patch->name);
            return_if_al();
        }
        // if (abi::code_mods && abi::run_changed(...)) return;
        bytes({0x49, 0x8B, 0x47, kCodeMods, 0x80, 0x38, 0x00}); // mov rax, [r15 + kCodeMods]; cmp byte [rax], 0
        const auto mods = jump_later(kNotEqual);
        const auto unchanged = position();
        guards();
        write_block(function_.entry);
        for (const auto l : function_.labels)
            if (l != function_.entry) write_block(l);
        if (unknown_jump_.used) {
            bind(unknown_jump_);
            load_stack(eax, 0);
            jump_switch(function_.labels);
        }
        bind(mismatch_);
        load(eax, 31);
        const std::vector<std::uint32_t> known(continuations_.begin(), continuations_.end());
        Label leave;
        search(known, 0, known.size(), leave);
        bind(leave);
        leave_function();
        patch_jump(mods, position());
        mov(edx, function_.entry);
        call(Helper::RunChanged);
        return_if_al();
        jump_to(unchanged);
        for (std::size_t i = 0; i < slow_.size(); ++i) { // grows never while this runs
            const Slow &s = slow_[i];
            patch_jump(s.from, position());
            if (s.helper == Helper::Overflow) {
                mov(edx, s.pc);
                mov_r8(s.word);
                call(s.helper);
                continue;
            }
            if (s.helper == Helper::Execute) execute(s.word);
            else call(s.helper);
            jump_to(s.back);
        }
        for (const auto &[at, target] : label_jumps_) {
            const auto l = labels_.find(target);
            if (l == labels_.end()) throw std::logic_error("jump to a block that was not written");
            patch_jump(at, l->second);
        }
        return std::move(out_);
    }

private:
    static constexpr std::size_t kDataWords = 32; // as in recomp/emitter.cpp

    struct Label {
        std::vector<std::uint32_t> from;
        bool used{};
    };
    struct Slow {
        std::uint32_t from, back;
        Helper helper;
        std::uint32_t pc{}, word{};
    };

    // Bytes.
    std::uint32_t position() const { return static_cast<std::uint32_t>(out_.code.size()); }
    void byte(std::uint32_t b) { out_.code.push_back(static_cast<std::uint8_t>(b)); }
    void bytes(std::initializer_list<std::uint32_t> list) { for (const auto b : list) byte(b); }
    void word(std::uint32_t w) { for (int i = 0; i < 4; ++i) byte((w >> (8 * i)) & 0xFFu); }
    void set_word(std::uint32_t at, std::uint32_t w) { for (std::uint32_t i = 0; i < 4; ++i) out_.code[at + i] = static_cast<std::uint8_t>(w >> (8 * i)); }
    void fix(Fixup::Kind kind, std::uint32_t value) {
        out_.fixups.push_back({position(), kind, value});
        word(0);
    }

    // Jumps. `at` is where a jump's distance is.
    void patch_jump(std::uint32_t at, std::uint32_t target) { set_word(at, target - (at + 4u)); }
    std::uint32_t jump_later(Condition c) { bytes({0x0F, 0x80u + c}); word(0); return position() - 4u; }
    std::uint32_t jump_later() { byte(0xE9); word(0); return position() - 4u; }
    void jump_to(std::uint32_t target) { patch_jump(jump_later(), target); }
    void jump(Label &l) { l.used = true; l.from.push_back(jump_later()); }
    void jump(Condition c, Label &l) { l.used = true; l.from.push_back(jump_later(c)); }
    void bind(Label &l) {
        for (const auto at : l.from) patch_jump(at, position());
        if (l.used) last_bound_ = position();
    }
    void jump_label(std::uint32_t pc) { label_jumps_.emplace_back(jump_later(), pc); }
    void jump_label(Condition c, std::uint32_t pc) { label_jumps_.emplace_back(jump_later(c), pc); }

    // Memory at rbx + offset: opcode with `reg` in the ModRM byte.
    void at_context(std::uint32_t reg, std::int32_t offset) {
        if (offset >= -128 && offset < 128) { byte(0x43u | reg << 3u); byte(static_cast<std::uint8_t>(offset)); }
        else { byte(0x83u | reg << 3u); word(static_cast<std::uint32_t>(offset)); }
    }
    void load_at(Register r, std::int32_t offset) { byte(0x8B); at_context(r, offset); }
    void store_at(std::int32_t offset, Register r) { byte(0x89); at_context(r, offset); }
    void store_value_at(std::int32_t offset, std::uint32_t value) { byte(0xC7); at_context(0, offset); word(value); }
    void load_float(std::uint32_t x, std::int32_t offset) { bytes({0xF3, 0x0F, 0x10}); at_context(x, offset); }
    void store_float(std::int32_t offset, std::uint32_t x) { bytes({0xF3, 0x0F, 0x11}); at_context(x, offset); }

    void mov(Register r, std::uint32_t value) {
        if (value == 0) bytes({0x31, 0xC0u | r << 3u | r}); // changes the flags
        else { byte(0xB8u + r); word(value); }
    }
    void mov_r8(std::uint32_t value) { bytes({0x41, 0xB8}); word(value); }
    void load(Register r, std::uint32_t i) { if (i == 0) mov(r, 0); else load_at(r, gpr(i)); }
    void store(std::uint32_t i, Register r) { if (i != 0) store_at(gpr(i), r); }
    void store_value(std::uint32_t i, std::uint32_t value) { if (i != 0) store_value_at(gpr(i), value); }
    void load_stack(Register r, std::uint32_t offset) { bytes({0x8B, 0x44u | r << 3u, 0x24, offset}); }

    // eax <op> guest register; `op` is the opcode's row (add 0, or 1, and 4, sub 5, xor 6, cmp 7).
    void with(std::uint32_t op, std::uint32_t i) {
        if (i == 0) bytes({0x83, 0xC0u | op << 3u, 0x00});
        else { byte(op * 8u + 3u); at_context(eax, gpr(i)); }
    }
    void with_value(std::uint32_t op, std::uint32_t value) {
        const auto s = static_cast<std::int32_t>(value);
        if (s >= -128 && s < 128) bytes({0x83, 0xC0u | op << 3u, value & 0xFFu});
        else { byte(op * 8u + 5u); word(value); }
    }
    void set_flag(Condition c) { bytes({0x0F, 0x90u + c, 0xC0, 0x0F, 0xB6, 0xC0}); } // setcc al; movzx eax, al

    // Calls into the program.
    void call(Helper h) { byte(0xE8); fix(Fixup::Kind::Stub, static_cast<std::uint32_t>(h)); }
    void tail(Helper h) { release(); byte(0xE9); fix(Fixup::Kind::Stub, static_cast<std::uint32_t>(h)); }
    void release() { bytes({0x48, 0x83, 0xC4, kFrame}); } // add rsp, kFrame
    void leave_function() { release(); byte(0xC3); }
    void return_if_al() {
        bytes({0x84, 0xC0, 0x74, 0x05}); // test al, al; jz over
        leave_function();
    }
    std::uint32_t name_number(const std::string &name) { out_.names.push_back(name); return static_cast<std::uint32_t>(out_.names.size() - 1); }
    void call_named(Helper h, const std::string &name) {
        byte(0xB8u + edx);
        fix(Fixup::Kind::Name, name_number(name));
        call(h);
    }
    void execute(std::uint32_t instruction) {
        out_.words.push_back(instruction);
        byte(0xB8u + edx);
        fix(Fixup::Kind::Word, static_cast<std::uint32_t>(out_.words.size() - 1));
        call(Helper::Execute);
    }
    void unsupported(std::uint32_t pc, std::uint32_t instruction, const std::string &reason) {
        if (++unknown_ >= kDataWords) throw TooManyUnknown{};
        mov(edx, pc);
        mov_r8(instruction);
        bytes({0x41, 0xB9}); // mov r9d
        fix(Fixup::Kind::Name, name_number(reason));
        call(Helper::Unsupported); // does not return
    }

    void guards() {
        std::set<std::uint32_t> guarded;
        for (const auto g : input_.guards)
            if (function_.instructions.contains(g & ~3u)) guarded.insert(g & ~3u);
        if (guarded.empty()) return;
        Label changed, same;
        for (const auto at : guarded) {
            mov(eax, at);
            read(Helper::Load32);
            with_value(7, input_.memory->load32(at));
            jump(kNotEqual, changed);
        }
        jump(same);
        bind(changed);
        mov(edx, function_.entry);
        tail(Helper::Interpret);
        bind(same);
    }

    // Guest memory: eax the address, ecx what is stored. RAM is read here, all else by the program.
    void check(std::uint32_t limit, Helper slow, std::uint32_t slow_word = 0) {
        bytes({0x89, 0xC2, 0x81, 0xE2}); // mov edx, eax; and edx, ...
        word(0x1FFFFFFFu);
        bytes({0x81, 0xEA}); // sub edx, ...
        word(0x08000000u);
        bytes({0x41, 0x3B, 0x57, limit}); // cmp edx, [r15 + limit]
        slow_.push_back({jump_later(kNotBelow), 0, slow, 0, slow_word});
    }
    void in_ram(std::uint32_t reg) { bytes({0x44u | reg << 3u, 0x15, 0x00}); } // [r13 + rdx]
    void done() { slow_.back().back = position(); last_bound_ = position(); }
    void address(const DecodedInstruction &d, std::int32_t offset) {
        if (d.rs == 0) return mov(eax, static_cast<std::uint32_t>(offset));
        load(eax, d.rs);
        if (offset != 0) with_value(0, static_cast<std::uint32_t>(offset));
    }
    void read(Helper h) {
        switch (h) {
        case Helper::Load8: check(kLoadLimits, h); bytes({0x41, 0x0F, 0xB6}); break;
        case Helper::Load8Signed: check(kLoadLimits, h); bytes({0x41, 0x0F, 0xBE}); break;
        case Helper::Load16: check(kLoadLimits + 4, h); bytes({0x41, 0x0F, 0xB7}); break;
        case Helper::Load16Signed: check(kLoadLimits + 4, h); bytes({0x41, 0x0F, 0xBF}); break;
        default: check(kLoadLimits + 8, Helper::Load32); bytes({0x41, 0x8B}); break;
        }
        in_ram(eax);
        done();
    }
    void write(Helper h) {
        switch (h) {
        case Helper::Store8: check(kStoreLimits, h); bytes({0x41, 0x88}); break;
        case Helper::Store16: check(kStoreLimits + 4, h); bytes({0x66, 0x41, 0x89}); break;
        default: check(kStoreLimits + 8, Helper::Store32); bytes({0x41, 0x89}); break;
        }
        in_ram(ecx);
        done();
    }
    // The two halves of a word that need not be aligned. ecx: the bits the word moves by, edx: the aligned word in RAM.
    void unaligned_word(const DecodedInstruction &d, bool store_it, bool left) {
        if (d.rt == 0 && !store_it) return execute(d.word);
        address(d, static_cast<std::int16_t>(d.immediate));
        check((store_it ? kStoreLimits : kLoadLimits) + 8, Helper::Execute, d.word);
        bytes({0x89, 0xC1, 0x83, 0xE1, 0x03, 0xC1, 0xE1, 0x03}); // mov ecx, eax; and ecx, 3; shl ecx, 3
        if (left) bytes({0x83, 0xF1, 0x18});                      // xor ecx, 24: 24 less them
        bytes({0x83, 0xE2, 0xFC});                                // and edx, ~3
        const std::uint32_t row = left != store_it ? 4u : 5u;     // shl for lwl and swr, shr for lwr and swl
        const auto by_cl = [&](Register r) { bytes({0xD3, 0xC0u | row << 3u | r}); };
        const auto kept = [&](Register r) { mov(r, 0xFFFFFFFFu); by_cl(r); bytes({0xF7, 0xD0u | r}); }; // the bits that stay
        if (store_it) {
            load(eax, d.rt);
            by_cl(eax);
            bytes({0x41, 0x89, 0xC0}); // mov r8d, eax
            kept(eax);
            bytes({0x41, 0x23}); in_ram(eax); // and eax, [the word]
            bytes({0x44, 0x09, 0xC0});        // or eax, r8d
            bytes({0x41, 0x89}); in_ram(eax);
        } else {
            bytes({0x41, 0x8B}); in_ram(eax);
            by_cl(eax);
            kept(edx);
            byte(0x23); at_context(edx, gpr(d.rt)); // and edx, [rt]
            bytes({0x09, 0xD0});                    // or eax, edx
            store(d.rt, eax);
        }
        done();
    }
    void load_quad(const DecodedInstruction &d, bool store_it) {
        const std::uint32_t vector = ((d.word >> 16u) & 0x1Fu) | ((d.word & 1u) << 5u);
        const auto first = Ctx::vfpu_vector_lane_index(vector, 4u, 0u);
        const bool together = Ctx::vfpu_vector_lane_index(vector, 4u, 3u) == first + 3u;
        address(d, static_cast<std::int16_t>(d.word & 0xFFFCu));
        check((store_it ? kStoreLimits : kLoadLimits) + 12, Helper::Execute, d.word);
        const auto ram = [&] { bytes({0x41, 0x0F, store_it ? 0x11u : 0x10u}); in_ram(0); };
        const auto context = [&] { bytes({0x0F, store_it ? 0x10u : 0x11u}); at_context(0, lane(first)); };
        if (together) {
            if (store_it) { context(); ram(); }
            else { ram(); context(); }
        } else {
            for (std::uint32_t i = 0; i < 4; ++i) {
                const auto at = lane(Ctx::vfpu_vector_lane_index(vector, 4u, i));
                if (store_it) load_at(eax, at);
                bytes({0x41, store_it ? 0x89u : 0x8Bu, 0x44, 0x15, i * 4u}); // [r13 + rdx + i * 4]
                if (!store_it) store_at(at, eax);
            }
        }
        done();
    }

    // Code for an instruction with an immediate patch: the first form switched on, else the original.
    void instruction(const DecodedInstruction &d, std::uint32_t pc) {
        const auto *patch = patch_at(pc);
        if (patch == nullptr || patch->kind != InstructionPatch::Kind::Immediate) return plain(d, pc);
        std::vector<std::pair<std::string, std::uint16_t>> forms{{patch->name, patch->immediate}};
        forms.insert(forms.end(), patch->alternatives.begin(), patch->alternatives.end());
        Label end;
        for (const auto &[name, immediate] : forms) {
            Label next;
            call_named(Helper::PatchEnabled, name);
            bytes({0x84, 0xC0}); // test al, al
            jump(kEqual, next);
            plain(psprecomp::decode_allegrex((d.word & 0xFFFF0000u) | immediate), pc);
            jump(end);
            bind(next);
        }
        plain(d, pc);
        bind(end);
    }

    void shift(std::uint32_t op, std::uint32_t to, std::uint32_t from, std::uint32_t amount) {
        load(eax, from);
        if (amount != 0) bytes({0xC1, 0xC0u | op << 3u, amount});
        store(to, eax);
    }
    void shift_by_register(std::uint32_t op, const DecodedInstruction &d) {
        load(ecx, d.rs);
        load(eax, d.rt);
        bytes({0xD3, 0xC0u | op << 3u});
        store(d.rd, eax);
    }
    void arithmetic(std::uint32_t op, const DecodedInstruction &d) {
        load(eax, d.rs);
        with(op, d.rt);
        store(d.rd, eax);
    }
    void logic_value(std::uint32_t op, const DecodedInstruction &d) {
        load(eax, d.rs);
        with_value(op, static_cast<std::uint16_t>(d.immediate));
        store(d.rt, eax);
    }
    void trapping(std::uint32_t op, const DecodedInstruction &d, std::uint32_t pc) {
        load(eax, d.rs);
        with(op, d.rt);
        slow_.push_back({jump_later(kOverflow), 0, Helper::Overflow, pc, d.word});
        store(d.rd, eax);
    }
    void float_operation(std::uint32_t op, const DecodedInstruction &d) {
        load_float(0, fpr(d.rd));
        bytes({0xF3, 0x0F, op});
        at_context(0, fpr(d.rt));
    }

    void plain(const DecodedInstruction &d, std::uint32_t pc) {
        const std::int32_t imm = d.immediate;
        switch (d.kind) {
        case K::Nop: case K::Cache: return;
        case K::Sync: return call(Helper::Barrier);
        case K::Addiu:
            if (d.rt == 0) return;
            if (d.rs == 0) return store_value(d.rt, static_cast<std::uint32_t>(imm));
            if (d.rs == d.rt) {
                const bool small = imm >= -128 && imm < 128;
                byte(small ? 0x83 : 0x81);
                at_context(0, gpr(d.rt));
                if (small) byte(static_cast<std::uint8_t>(imm)); else word(static_cast<std::uint32_t>(imm));
                return;
            }
            load(eax, d.rs);
            with_value(0, static_cast<std::uint32_t>(imm));
            return store(d.rt, eax);
        case K::Slti: load(eax, d.rs); with_value(7, static_cast<std::uint32_t>(imm)); set_flag(kLess); return store(d.rt, eax);
        case K::Sltiu: load(eax, d.rs); with_value(7, static_cast<std::uint32_t>(imm)); set_flag(kBelow); return store(d.rt, eax);
        case K::Andi: return logic_value(4, d);
        case K::Ori: return logic_value(1, d);
        case K::Xori: return logic_value(6, d);
        case K::Lui: return store_value(d.rt, static_cast<std::uint32_t>(static_cast<std::uint16_t>(d.immediate)) << 16u);
        case K::Add: return trapping(0, d, pc);
        case K::Sub: return trapping(5, d, pc);
        case K::Addu: return arithmetic(0, d);
        case K::Subu: return arithmetic(5, d);
        case K::And: return arithmetic(4, d);
        case K::Or: return arithmetic(1, d);
        case K::Xor: return arithmetic(6, d);
        case K::Nor: load(eax, d.rs); with(1, d.rt); bytes({0xF7, 0xD0}); return store(d.rd, eax);
        case K::Slt: load(eax, d.rs); with(7, d.rt); set_flag(kLess); return store(d.rd, eax);
        case K::Sltu: load(eax, d.rs); with(7, d.rt); set_flag(kBelow); return store(d.rd, eax);
        case K::Max: case K::Min:
            load(eax, d.rs);
            load(ecx, d.rt);
            bytes({0x39, 0xC8, 0x0F, 0x40u + (d.kind == K::Max ? kNotGreater : kNotLess), 0xC1}); // cmp eax, ecx; cmovcc eax, ecx
            return store(d.rd, eax);
        case K::Movz: case K::Movn: {
            load(eax, d.rt);
            bytes({0x85, 0xC0}); // test eax, eax
            Label skip;
            jump(d.kind == K::Movz ? kNotEqual : kEqual, skip);
            load(eax, d.rs);
            store(d.rd, eax);
            return bind(skip);
        }
        case K::Sll: return shift(4, d.rd, d.rt, d.sa);
        case K::Srl: return shift(5, d.rd, d.rt, d.sa);
        case K::Sra: return shift(7, d.rd, d.rt, d.sa);
        case K::Rotr: return shift(1, d.rd, d.rt, d.sa);
        case K::Sllv: return shift_by_register(4, d);
        case K::Srlv: return shift_by_register(5, d);
        case K::Srav: return shift_by_register(7, d);
        case K::Rotrv: return shift_by_register(1, d);
        case K::Clz: case K::Clo:
            load(eax, d.rs);
            if (d.kind == K::Clo) bytes({0xF7, 0xD0});
            mov(ecx, 63);
            bytes({0x0F, 0xBD, 0xC0, 0x0F, 0x44, 0xC1, 0x83, 0xF0, 31}); // bsr eax, eax; cmovz eax, ecx; xor eax, 31
            return store(d.rd, eax);
        case K::Ext: {
            const std::uint32_t size = d.rd + 1u;
            load(eax, d.rs);
            if (d.sa != 0) bytes({0xC1, 0xE8, d.sa});
            if (size < 32u) with_value(4, (1u << size) - 1u);
            return store(d.rt, eax);
        }
        case K::Ins: {
            const std::uint32_t size = d.rd >= d.sa ? d.rd - d.sa + 1u : 0u;
            const std::uint32_t mask = size == 32u ? 0xFFFFFFFFu : (1u << size) - 1u;
            load(eax, d.rs);
            with_value(4, mask);
            if (d.sa != 0) bytes({0xC1, 0xE0, d.sa});
            load(ecx, d.rt);
            bytes({0x81, 0xE1}); // and ecx, ...
            word(~(mask << d.sa));
            bytes({0x09, 0xC8}); // or eax, ecx
            return store(d.rt, eax);
        }
        case K::Seb: load(eax, d.rt); bytes({0x0F, 0xBE, 0xC0}); return store(d.rd, eax);
        case K::Seh: load(eax, d.rt); bytes({0x0F, 0xBF, 0xC0}); return store(d.rd, eax);
        case K::Wsbw: load(eax, d.rt); bytes({0x0F, 0xC8}); return store(d.rd, eax);
        case K::Wsbh: load(eax, d.rt); bytes({0x0F, 0xC8, 0xC1, 0xC0, 16}); return store(d.rd, eax);
        case K::Lw: address(d, imm); read(Helper::Load32); return store(d.rt, eax);
        case K::Lh: address(d, imm); read(Helper::Load16Signed); return store(d.rt, eax);
        case K::Lhu: address(d, imm); read(Helper::Load16); return store(d.rt, eax);
        case K::Lb: address(d, imm); read(Helper::Load8Signed); return store(d.rt, eax);
        case K::Lwl: return unaligned_word(d, false, true);
        case K::Lwr: return unaligned_word(d, false, false);
        case K::Swl: return unaligned_word(d, true, true);
        case K::Swr: return unaligned_word(d, true, false);
        case K::Lbu: address(d, imm); read(Helper::Load8); return store(d.rt, eax);
        case K::Sw: address(d, imm); load(ecx, d.rt); return write(Helper::Store32);
        case K::Sh: address(d, imm); load(ecx, d.rt); return write(Helper::Store16);
        case K::Sb: address(d, imm); load(ecx, d.rt); return write(Helper::Store8);
        case K::Lwc1: address(d, imm); read(Helper::Load32); return store_at(fpr(d.rt), eax);
        case K::Swc1: address(d, imm); load_at(ecx, fpr(d.rt)); return write(Helper::Store32);
        case K::Mfhi: load_at(eax, kHi); return store(d.rd, eax);
        case K::Mflo: load_at(eax, kLo); return store(d.rd, eax);
        case K::Mthi: load(eax, d.rs); return store_at(kHi, eax);
        case K::Mtlo: load(eax, d.rs); return store_at(kLo, eax);
        case K::Mult: case K::Multu:
            load(eax, d.rs);
            load(ecx, d.rt);
            bytes({0xF7, d.kind == K::Mult ? 0xE9u : 0xE1u}); // imul/mul ecx
            store_at(kLo, eax);
            return store_at(kHi, edx);
        case K::Div: case K::Divu: {
            Label special, end;
            load(ecx, d.rt);
            if (d.kind == K::Div) { // a divisor of 0 or -1
                bytes({0x8D, 0x51, 0x01, 0x83, 0xFA, 0x01}); // lea edx, [rcx + 1]; cmp edx, 1
                jump(kNotAbove, special);
                load(eax, d.rs);
                bytes({0x99, 0xF7, 0xF9}); // cdq; idiv ecx
            } else {
                bytes({0x85, 0xC9});
                jump(kEqual, special);
                load(eax, d.rs);
                bytes({0x31, 0xD2, 0xF7, 0xF1}); // xor edx, edx; div ecx
            }
            store_at(kLo, eax);
            store_at(kHi, edx);
            jump(end);
            bind(special);
            execute(d.word);
            return bind(end);
        }
        case K::Mfc1: load_at(eax, fpr(d.rd)); return store(d.rt, eax);
        case K::Mtc1: load(eax, d.rt); return store_at(fpr(d.rd), eax);
        case K::Cfc1: if (d.rd != 31u) break; load_at(eax, kFcr31); return store(d.rt, eax);
        case K::Ctc1: if (d.rd != 31u) break; load(eax, d.rt); with_value(4, 0x0181FFFFu); return store_at(kFcr31, eax);
        case K::AddS: float_operation(0x58, d); return store_float(fpr(d.sa), 0);
        case K::SubS: float_operation(0x5C, d); return store_float(fpr(d.sa), 0);
        case K::DivS: float_operation(0x5E, d); return store_float(fpr(d.sa), 0);
        case K::MulS: { // infinity times zero is a NaN of its own
            float_operation(0x59, d);
            bytes({0x0F, 0x2E, 0xC0}); // ucomiss xmm0, xmm0
            Label special, end;
            jump(kParity, special);
            store_float(fpr(d.sa), 0);
            jump(end);
            bind(special);
            mov(edx, d.word);
            call(Helper::MulSpecial);
            return bind(end);
        }
        case K::SqrtS: bytes({0xF3, 0x0F, 0x51}); at_context(0, fpr(d.rd)); return store_float(fpr(d.sa), 0);
        case K::AbsS: load_at(eax, fpr(d.rd)); with_value(4, 0x7FFFFFFFu); return store_at(fpr(d.sa), eax);
        case K::NegS: load_at(eax, fpr(d.rd)); with_value(6, 0x80000000u); return store_at(fpr(d.sa), eax);
        case K::MovS: load_at(eax, fpr(d.rd)); return store_at(fpr(d.sa), eax);
        case K::CvtSW: bytes({0x0F, 0x57, 0xC0, 0xF3, 0x0F, 0x2A}); at_context(0, fpr(d.rd)); return store_float(fpr(d.sa), 0);
        case K::TruncWS: { // out of range gives 0x80000000: the program looks again
            bytes({0xF3, 0x0F, 0x2C}); // cvttss2si eax, ...
            at_context(0, fpr(d.rd));
            with_value(7, 0x80000000u);
            Label special, end;
            jump(kEqual, special);
            store_at(fpr(d.sa), eax);
            jump(end);
            bind(special);
            execute(d.word);
            return bind(end);
        }
        case K::FpuCompare: return compare(d);
        case K::Mfv: {
            const std::uint32_t r = d.word & 0xFFu;
            if (r >= 144u) return store_value(d.rt, 0);
            load_at(eax, vector_scalar(r));
            return store(d.rt, eax);
        }
        case K::Mtv: {
            const std::uint32_t r = d.word & 0xFFu;
            if (r >= 144u) return;
            load(eax, d.rt);
            return store_at(vector_scalar(r), eax);
        }
        case K::Lvs: case K::Svs: {
            const std::uint32_t r = ((d.word >> 16u) & 0x1Fu) | ((d.word & 3u) << 5u);
            address(d, static_cast<std::int16_t>(d.word & 0xFFFCu));
            if (d.kind == K::Lvs) { read(Helper::Load32); return store_at(vector_scalar(r), eax); }
            load_at(ecx, vector_scalar(r));
            return write(Helper::Store32);
        }
        case K::Lvq: return load_quad(d, false);
        case K::Svq: return load_quad(d, true);
        case K::Vpfx: {
            const std::uint32_t which = (d.word >> 24u) & 3u;
            return store_value_at(control(which), d.word & (which == 2u ? 0x00000FFFu : 0x000FFFFFu));
        }
        case K::Vflush:
            if ((d.word & 0xFFFF0000u) == 0xFFFF0000u) return;
            store_value_at(control(0), 0xE4u);
            store_value_at(control(1), 0xE4u);
            return store_value_at(control(2), 0u);
        default: break;
        }
        if (recomp::is_multiply_accumulate(d.word) && d.kind == K::Unsupported) {
            const std::uint32_t funct = d.word & 0x3Fu;
            const bool is_signed = funct == 0x1Cu || funct == 0x2Eu, subtract = funct >= 0x2Eu;
            load(eax, (d.word >> 21u) & 31u);
            load(ecx, (d.word >> 16u) & 31u);
            bytes({0xF7, is_signed ? 0xE9u : 0xE1u});
            byte(subtract ? 0x29 : 0x01); at_context(eax, kLo); // sub/add [lo], eax
            byte(subtract ? 0x19 : 0x11); at_context(edx, kHi); // sbb/adc [hi], edx
            return;
        }
        // The rest is for the interpreter's code, unless the C++ emitter does not know it either: then what it says.
        const std::string text = recomp::emit_instruction(d, pc);
        if (text.find("abi::unsupported(") == std::string::npos) return execute(d.word);
        const auto start = text.find('"'), end = text.rfind('"');
        unsupported(pc, d.word, start != std::string::npos && end > start ? text.substr(start + 1, end - start - 1) : "unknown");
    }

    static std::int32_t vector_scalar(std::uint32_t r) { return r < 128u ? lane(Ctx::vfpu_scalar_index(r)) : control(r - 128u); }

    void compare(const DecodedInstruction &d) {
        const std::uint32_t condition = d.word & 7u;
        if (condition == 0) mov(eax, 0);
        else {
            load_float(0, fpr(d.rd));
            load_float(1, fpr(d.rt));
            const auto predicate = [&](std::uint32_t to, std::uint32_t p) { bytes({0xF3, 0x0F, 0xC2, 0xC1u | to << 3u, p}); }; // cmpss to, xmm1
            if (condition == 1) predicate(0, 3); // unordered
            else {
                if ((condition & 1u) != 0) { bytes({0x0F, 0x28, 0xD0}); predicate(2, 3); } // movaps xmm2, xmm0
                predicate(0, condition / 2u == 1u ? 0u : condition / 2u == 2u ? 1u : 2u);
                if ((condition & 1u) != 0) bytes({0x0F, 0x56, 0xC2}); // orps xmm0, xmm2
            }
            bytes({0x66, 0x0F, 0x7E, 0xC0}); // movd eax, xmm0
            with_value(4, kFpuCondition);
        }
        load_at(ecx, kFcr31);
        bytes({0x81, 0xE1});
        word(~kFpuCondition);
        bytes({0x09, 0xC8});
        store_at(kFcr31, eax);
    }

    // Control flow.
    [[nodiscard]] const InstructionPatch *patch_at(std::uint32_t pc) const {
        const auto it = input_.patches.find(pc);
        return it != input_.patches.end() ? &it->second : nullptr;
    }
    [[nodiscard]] DecodedInstruction decode(std::uint32_t pc) const { return psprecomp::decode_allegrex(input_.memory->load32(pc)); }

    // A call to a known address, or (`leaving`) the end of this function in one.
    void transfer(std::uint32_t target, bool leaving) {
        if (const auto it = analysis_.import_by_stub.find(target); it != analysis_.import_by_stub.end()) {
            mov(edx, static_cast<std::uint32_t>(it->second));
            return leaving ? tail(Helper::CallImport) : call(Helper::CallImport);
        }
        if (analysis_.functions.contains(target)) {
            if (leaving) release();
            byte(leaving ? 0xE9 : 0xE8);
            return fix(Fixup::Kind::Function, target);
        }
        mov(edx, target);
        leaving ? tail(Helper::Jump) : call(Helper::Call);
    }
    void return_check(std::uint32_t link, std::uint32_t after) {
        if (link == 0) { mov(eax, 0); with_value(7, after); }
        else { byte(0x81); at_context(7, gpr(link)); word(after); }
        jump(kNotEqual, mismatch_);
        if (function_.labels.contains(after)) continuations_.insert(after);
    }
    void go_to(std::uint32_t target) {
        if (!function_.labels.contains(target)) return transfer(target, true);
        if (target <= transfer_pc_) { // a loop: abi::poll_interrupts
            bytes({0x41, 0x80, 0x3C, 0x24, 0x00}); // cmp byte [r12], 0
            jump_label(kEqual, target);
            call(Helper::ServiceInterrupts);
        }
        jump_label(target);
    }
    void go_to_if(Condition c, std::uint32_t target) {
        if (function_.labels.contains(target) && target > transfer_pc_) return jump_label(c, target);
        Label over;
        jump(opposite(c), over);
        go_to(target);
        bind(over);
    }

    // eax is one of `cases`: to its block, by halves.
    void search(const std::vector<std::uint32_t> &cases, std::size_t from, std::size_t to, Label &none) {
        if (from == to) return jump(none);
        const std::size_t middle = from + (to - from) / 2;
        byte(0x3D); // cmp eax, ...
        word(cases[middle]);
        jump_label(kEqual, cases[middle]);
        if (to - from == 1) return jump(none);
        Label above;
        jump(kGreater, above); // signed is fine: any fixed order of the addresses will do, and they are all positive
        search(cases, from, middle, none);
        bind(above);
        search(cases, middle + 1, to, none);
    }
    void jump_switch(const std::set<std::uint32_t> &cases) {
        const std::vector<std::uint32_t> list(cases.begin(), cases.end());
        Label none;
        search(list, 0, list.size(), none);
        bind(none);
        bytes({0x89, 0xC2}); // mov edx, eax
        tail(Helper::Jump);
    }

    Condition condition(const DecodedInstruction &d) {
        const auto zero = [&] { // compares rs with 0
            if (d.rs == 0) { mov(eax, 0); bytes({0x85, 0xC0}); }
            else { byte(0x83); at_context(7, gpr(d.rs)); byte(0); }
        };
        const auto test = [&](std::int32_t at, std::uint32_t bit) { byte(0xF7); at_context(0, at); word(bit); };
        switch (d.kind) {
        case K::Beq: case K::Beql: load(eax, d.rs); with(7, d.rt); return kEqual;
        case K::Bne: case K::Bnel: load(eax, d.rs); with(7, d.rt); return kNotEqual;
        case K::Blez: case K::Blezl: zero(); return kNotGreater;
        case K::Bgtz: case K::Bgtzl: zero(); return kGreater;
        case K::Bltz: case K::Bltzl: case K::Bltzal: case K::Bltzall: zero(); return kLess;
        case K::Bgez: case K::Bgezl: case K::Bgezal: case K::Bgezall: zero(); return kNotLess;
        case K::Bc1f: case K::Bc1fl: test(kFcr31, kFpuCondition); return kEqual;
        case K::Bc1t: case K::Bc1tl: test(kFcr31, kFpuCondition); return kNotEqual;
        case K::Bvf: case K::Bvfl: test(control(3), 1u << ((d.word >> 18u) & 7u)); return kEqual;
        case K::Bvt: case K::Bvtl: test(control(3), 1u << ((d.word >> 18u) & 7u)); return kNotEqual;
        default: throw std::logic_error("not a conditional branch");
        }
    }
    void keep(Condition c) { bytes({0x0F, 0x90u + c, 0x44, 0x24, 0x04}); } // setcc [rsp + 4]
    Condition kept() { bytes({0x80, 0x7C, 0x24, 0x04, 0x00}); return kNotEqual; }

    void write_block(std::uint32_t start) {
        // A jump here from right before is no jump.
        if (!label_jumps_.empty() && label_jumps_.back().second == start && label_jumps_.back().first + 4u == position() &&
            last_bound_ != position() && out_.code[position() - 5u] == 0xE9u) {
            out_.code.resize(position() - 5u);
            label_jumps_.pop_back();
        }
        labels_[start] = position();
        last_bound_ = position();
        std::uint32_t pc = start;
        for (;;) {
            if (pc != start && function_.labels.contains(pc)) return jump_label(pc);
            if (!function_.instructions.contains(pc)) {
                mov(edx, pc);
                return tail(Helper::Jump);
            }
            const auto d = decode(pc);
            if (const auto *patch = patch_at(pc); patch != nullptr && patch->kind == InstructionPatch::Kind::Call) call_named(Helper::Hook, patch->name);
            if (!d.has_delay_slot() && d.kind != K::Jr && d.kind != K::Jalr) {
                instruction(d, pc);
                if (recomp::ends_block(d)) return;
                pc += 4u;
                continue;
            }
            return control_transfer(d, pc);
        }
    }

    void control_transfer(const DecodedInstruction &d, std::uint32_t pc) {
        transfer_pc_ = pc;
        const auto slot = decode(pc + 4u);
        if (slot.is_control_flow() || slot.kind == K::Jr || slot.kind == K::Jalr)
            return unsupported(pc + 4u, slot.word, "control transfer in a delay slot");
        const std::uint32_t after = pc + 8u;
        const std::uint32_t branch_target = pc + 4u + static_cast<std::uint32_t>(static_cast<std::int32_t>(d.immediate) * 4);

        if (is_link_branch(d.kind)) {
            keep(condition(d));
            store_value(31, after);
            Label over;
            if (is_likely(d.kind)) {
                jump(opposite(kept()), over);
                instruction(slot, pc + 4u);
            } else {
                instruction(slot, pc + 4u);
                jump(opposite(kept()), over);
            }
            transfer(branch_target, false);
            bind(over);
            return_check(31u, after);
            return go_to(after);
        }
        switch (d.kind) {
        case K::J:
            instruction(slot, pc + 4u);
            return go_to(((pc + 4u) & 0xF0000000u) | (d.target << 2u));
        case K::Jal:
            store_value(31, after);
            instruction(slot, pc + 4u);
            transfer(((pc + 4u) & 0xF0000000u) | (d.target << 2u), false);
            return_check(31u, after);
            return go_to(after);
        case K::Jalr: {
            const std::uint32_t link = d.rd == 0u ? 31u : d.rd;
            load(eax, d.rs);
            bytes({0x89, 0x04, 0x24}); // mov [rsp], eax
            store_value(link, after);
            instruction(slot, pc + 4u);
            load_stack(edx, 0);
            call(Helper::Call);
            return_check(link, after);
            return go_to(after);
        }
        case K::Jr: {
            if (d.rs == 31u) {
                instruction(slot, pc + 4u);
                return leave_function();
            }
            if (d.rs == 0u) return unsupported(pc, d.word, "jump to address 0"); // data read as code (analysis.cpp)
            load(eax, d.rs);
            bytes({0x89, 0x04, 0x24});
            instruction(slot, pc + 4u);
            if (function_.tail_jumps.contains(pc)) {
                load_stack(edx, 0);
                return tail(Helper::Jump);
            }
            const auto it = function_.jump_tables.find(pc);
            if (it == function_.jump_tables.end()) return jump(unknown_jump_);
            load_stack(eax, 0);
            return jump_switch({it->second.targets.begin(), it->second.targets.end()});
        }
        default: break;
        }
        if (recomp::is_unconditional_branch(d)) {
            instruction(slot, pc + 4u);
            return go_to(branch_target);
        }
        // A Never patch makes the branch behave as not taken while its switch is on.
        const auto *patch = patch_at(pc);
        const bool never = patch != nullptr && patch->kind == InstructionPatch::Kind::Never;
        if (never) {
            call_named(Helper::PatchEnabled, patch->name);
            bytes({0x88, 0x44, 0x24, 0x08}); // mov [rsp + 8], al
        }
        Condition c = condition(d);
        if (never) {
            keep(c);
            bytes({0x80, 0x7C, 0x24, 0x08, 0x00}); // cmp byte [rsp + 8], 0
            Label off;
            jump(kEqual, off);
            bytes({0xC6, 0x44, 0x24, 0x04, 0x00}); // mov byte [rsp + 4], 0
            bind(off);
            c = kept();
        }
        if (is_likely(d.kind)) {
            Label over;
            jump(opposite(c), over);
            instruction(slot, pc + 4u);
            go_to(branch_target);
            bind(over);
        } else if (slot.kind == K::Nop) {
            go_to_if(c, branch_target);
        } else {
            if (!never) keep(c);
            instruction(slot, pc + 4u);
            go_to_if(kept(), branch_target);
        }
        go_to(after);
    }

    const recomp::ProgramInput &input_;
    const recomp::Analysis &analysis_;
    const recomp::Function &function_;
    FunctionCode out_;
    std::map<std::uint32_t, std::uint32_t> labels_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> label_jumps_;
    std::vector<Slow> slow_;
    std::set<std::uint32_t> continuations_;
    Label mismatch_, unknown_jump_;
    std::uint32_t transfer_pc_{}, last_bound_{UINT32_MAX};
    std::size_t unknown_{};
};

} // namespace

FunctionCode write_function(const recomp::ProgramInput &input, const recomp::Analysis &analysis, const recomp::Function &function) {
    try {
        return Writer{input, analysis, function}.write();
    } catch (const TooManyUnknown &) {
    } catch (const std::logic_error &) {
    }
    // mov edx, entry; jmp Interpret
    FunctionCode f;
    f.interpreted = true;
    f.code.push_back(0xBA);
    for (int i = 0; i < 4; ++i) f.code.push_back(static_cast<std::uint8_t>(function.entry >> (8 * i)));
    f.code.push_back(0xE9);
    f.fixups.push_back({6, Fixup::Kind::Stub, static_cast<std::uint32_t>(Helper::Interpret)});
    f.code.resize(10);
    return f;
}

} // namespace mhf::psp::direct
