// Direct code against the interpreter, instruction by instruction and in small programs of branches, patches, jump tables and
// overlays; exceptions through it; returns to another call; endless jumps; files that do not fit; too little memory. All guest
// code here is made up.
#include "check.hpp"
#include "file.hpp"
#include "image.hpp"
#include "instruction_emitter.hpp"
#include "interpreter.hpp"
#include "translate.hpp"

#include "mhf/psp/runtime.hpp"
#include "psprecomp/common.hpp"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <random>
#include <set>
#include <stdexcept>
#include <string>

// The nth allocation of this thread from now fails (0: none); with `g_fail_on` all after it too.
static thread_local long g_fail_at = 0;
static thread_local bool g_fail_on = false;
static void *allocate(std::size_t n) {
    if (g_fail_at > 0 && --g_fail_at == 0) {
        if (g_fail_on) g_fail_at = 1;
        throw std::bad_alloc();
    }
    if (void *p = std::malloc(n != 0 ? n : 1)) return p;
    throw std::bad_alloc();
}
void *operator new(std::size_t n) { return allocate(n); }
void *operator new[](std::size_t n) { return allocate(n); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

using namespace mhf::psp;
using module::Problem;
using K = psprecomp::OpcodeKind;

namespace {

constexpr std::uint32_t kCode = 0x08804000u, kReturn = 0x08000010u;
constexpr std::uint32_t kJrRa = 0x03E00008u, kNop = 0u;
constexpr direct::Identity kIdentity{"version", "TEST00001", "0123"};
const module::Expected kExpected{"version", "TEST00001", "0123"};

void throws(Runtime &, Context &) { throw std::runtime_error("from the host"); }
const HleFunction kTestLibrary[] = {{"TestLibrary", 1u, "test_throws", throws}};

// A runtime with `words` at kCode as direct code; `entries` are the functions' places in them.
struct Guest {
    Runtime rt{{}};
    std::unique_ptr<direct::Image> image = std::make_unique<direct::Image>();
    std::vector<char> file;
    std::vector<std::uint32_t> interpreted;

    explicit Guest(const std::vector<std::uint32_t> &words, const std::vector<std::uint32_t> &entries, recomp::ProgramInput input = {}) {
        write(rt, kCode, words);
        input.memory = &rt.memory();
        input.code = {{kCode, kCode + static_cast<std::uint32_t>(words.size()) * 4u}};
        for (const auto e : entries) input.extra_entries.push_back(kCode + e * 4u);
        recomp::EmitOptions o;
        o.program_name = "test";
        o.code_start = kCode;
        o.code_end = input.code[0].end;
        direct::TranslateOptions how;
        how.threads = 3;
        auto code = direct::translate(input, recomp::analyze(input), o, how);
        MHF_CHECK(code.has_value());
        interpreted = code->interpreted;
        file = direct::write_file({&*code, 1}, kIdentity);
        const auto r = image->load(file, kExpected, rt.memory().size());
        MHF_CHECK(r);
        if (!r) std::printf("%s\n", r.message.c_str());
        rt.add_hle(kTestLibrary);
        rt.add_program(*image->programs()[0]);
    }
    static void write(Runtime &to, std::uint32_t address, const std::vector<std::uint32_t> &words) {
        for (const auto w : words) to.memory().store32(address, w), address += 4u;
    }
    static Context context() {
        Context ctx{};
        ctx.gpr[29] = 0x09F00000u;
        ctx.gpr[31] = kReturn;
        return ctx;
    }
};

bool can_compare(std::uint32_t word) {
    const auto d = psprecomp::decode_allegrex(word);
    if (d.is_control_flow() || d.has_delay_slot() || d.kind == K::Jr || d.kind == K::Jalr || d.kind == K::Syscall) return false;
    if (d.kind == K::Add || d.kind == K::Sub) return false; // the interpreter does not trap
    if (recomp::ends_block(d)) return false;
    return recomp::emit_instruction(d, kCode).find("unsupported(") == std::string::npos;
}

struct Random {
    std::mt19937 next;
    std::uint32_t operator()() { return static_cast<std::uint32_t>(next()); }
    std::uint32_t number();
    std::uint32_t instruction(); // one that can be compared
    void fill(Context &ctx);
};
std::uint32_t Random::number() {
    auto &random = *this;
    static constexpr std::uint32_t kNumbers[] = {0, 1, 2, 31, 32, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0x3F800000u, 0xBF800000u, 0x7F800000u, 0xFF800000u,
                                                 0x4F000000u, 0xCF000000u, 0x00000001u, 0x3F000000u, 0x40200000u, 0x7F7FFFFFu};
    switch (random() % 4u) {
    case 0: return kNumbers[random() % std::size(kNumbers)];
    case 1: return (0x3E000000u + random() % 0x04000000u) | (random() & 0x80000000u); // a float of common size
    default: return random();
    }
}
std::uint32_t Random::instruction() {
    auto &random = *this;
    for (;;) { // every major opcode as often, and the crowded ones by their function
        std::uint32_t w = random();
        const std::uint32_t pick = random() % 8u;
        if (pick < 2) w &= 0x03FFFFFFu;                                   // SPECIAL
        if (pick == 2) w = (w & 0x001FFFFFu) | 0x46000000u;               // the FPU's single operations
        if (pick == 3) w = (w & 0x03FFFFFFu) | (0x1Fu << 26u);            // SPECIAL3
        if (pick == 4) w = (w & 0x03FFFFFFu) | (0x34u << 26u);            // VFPU4
        if (pick == 5) w = (w & 0x03FFFFFFu) | ((0x18u + random() % 4u) << 26u); // VFPU 0, 1, 3
        if (pick < 2 && (random() & 1u) != 0) w &= ~0x7C0u;
        if (can_compare(w)) return w;
    }
}
void Random::fill(Context &a) {
    for (int r = 1; r < 31; ++r) a.gpr[static_cast<std::size_t>(r)] = number();
    a.hi = number(), a.lo = number();
    a.fcr31 = (*this)() & 0x00800003u;
    for (auto &f : a.fpr) f = std::bit_cast<float>(number());
    for (auto &f : a.vfpu) f = std::bit_cast<float>(number());
    a.eat_vfpu_prefixes();
    a.vfpu_ctrl[3] = (*this)() & 0x3Fu;
}
bool same_registers(const Context &a, const Context &b) { return std::memcmp(&a, &b, offsetof(Context, vfpu_ctrl) + sizeof a.vfpu_ctrl) == 0; }

void test_instructions() {
    Random random{std::mt19937(20261228)};
    std::vector<std::uint32_t> words, tested;
    std::vector<std::uint32_t> entries;
    std::set<int> kinds;
    while (tested.size() < 40000) {
        const std::uint32_t w = random.instruction();
        kinds.insert(static_cast<int>(psprecomp::decode_allegrex(w).kind));
        entries.push_back(static_cast<std::uint32_t>(words.size()));
        tested.push_back(w);
        words.insert(words.end(), {w, kJrRa, kNop});
    }
    Guest g(words, entries);
    MHF_CHECK(g.interpreted.empty());
    constexpr std::uint32_t kData = 0x09000000u, kSize = 0x100u;
    int different = 0, thrown = 0;
    for (std::size_t i = 0; i < tested.size(); ++i) {
        const auto d = psprecomp::decode_allegrex(tested[i]);
        Context a = Guest::context();
        random.fill(a);
        if (random() % 4u == 0) for (int p = 0; p < 3; ++p) a.vfpu_ctrl[static_cast<std::size_t>(p)] = random() & 0xFFFFFu;
        const std::uint32_t op = tested[i] >> 26u;
        if (op >= 0x20u && op != 0x34u && op != 0x37u && op != 0x3Fu) { // memory: near kData, in RAM or the video memory
            const std::uint32_t where = random() % 16u; // now and then around the end of RAM, where some throw
            const std::uint32_t base = (where < 2 ? 0x44001000u : where == 2 ? 0x0BFFFF90u : kData) + 0x40u + (random() % 2u == 0 ? random() % 4u * 16u : random() % 0x44u); // aligned or not
            if (d.rs == 0 || d.rs == 31) continue;
            a.gpr[d.rs] = base - static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(tested[i] & (op >= 0x32u ? 0xFFFCu : 0xFFFFu))));
        }
        const bool writes = d.rt == 31 || d.rd == 31; // its own return address: goes astray
        if (writes && op != 0x11u && op < 0x31u) continue;
        std::vector<std::uint8_t> before(kSize), first(kSize), second(kSize);
        for (auto &b : before) b = static_cast<std::uint8_t>(random());
        const auto fill = [&] { g.rt.memory().copy_in(kData, before); g.rt.memory().copy_in(0x44001000u, before); };
        const auto read = [&](std::vector<std::uint8_t> &to) {
            g.rt.memory().copy_out(kData, to);
            std::vector<std::uint8_t> video(kSize);
            g.rt.memory().copy_out(0x44001000u, video);
            to.insert(to.end(), video.begin(), video.end());
        };
        Context b = a;
        std::string x, y;
        fill();
        try { interpret_instruction(g.rt, a, d); } catch (const std::exception &e) { x = e.what(); }
        read(first);
        fill();
        try { g.rt.call(b, kCode + entries[i] * 4u); } catch (const std::exception &e) { y = e.what(); }
        read(second);
        if (d.kind == K::MulS && a.fpr[d.sa] != a.fpr[d.sa]) { // the C++ emitter's own rule for infinity times zero
            const float p = b.fpr[d.sa];
            MHF_CHECK(p != p);
            continue;
        }
        thrown += !x.empty();
        const bool same = same_registers(a, b) && first == second && x == y; // where both throw, for the same reason
        if (!same && ++different <= 12) std::printf("  %08X %s differs%s%s\n", tested[i], d.mnemonic.c_str(), x.empty() ? "" : " (interpreter threw)", y.empty() ? "" : " (direct threw)");
    }
    std::printf("%zu instructions of %zu kinds, %d different, %d that threw\n", tested.size(), kinds.size(), different, thrown);
    MHF_CHECK(different == 0);
}

// add and sub against what recompiled C++ does (instruction_emitter.cpp): the same result, or the same end of the program with
// nothing written before it.
void test_overflow() {
    constexpr std::uint32_t kAdd = 0x00851020u, kSub = 0x00851022u; // $v0, $a0, $a1
    MHF_CHECK(recomp::emit_instruction(psprecomp::decode_allegrex(kAdd), kCode).find("execute_signed_add(2u, 4u, 5u)") != std::string::npos);
    MHF_CHECK(recomp::emit_instruction(psprecomp::decode_allegrex(kSub), kCode).find("execute_signed_sub(2u, 4u, 5u)") != std::string::npos);
    Guest g({kAdd, kJrRa, kNop, kSub, kJrRa, kNop}, {0, 3});
    constexpr std::uint32_t kValues[] = {0, 1, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, 0x40000000u, 0xC0000000u, 0xBFFFFFFFu};
    int ends = 0;
    for (const bool sub : {false, true})
        for (const auto x : kValues)
            for (const auto y : kValues) {
                Context expected = Guest::context();
                expected.gpr[4] = x, expected.gpr[5] = y, expected.gpr[2] = 0x1234u;
                Context ctx = expected;
                const std::uint32_t at = kCode + (sub ? 12u : 0u);
                if (sub ? expected.execute_signed_sub(2, 4, 5) : expected.execute_signed_add(2, 4, 5)) {
                    g.rt.call(ctx, at);
                    MHF_CHECK(ctx.gpr[2] == expected.gpr[2]);
                    continue;
                }
                ++ends;
                int pipes[2];
                MHF_CHECK(pipe(pipes) == 0);
                std::fflush(nullptr);
                const pid_t child = fork();
                if (child == 0) {
                    dup2(pipes[1], 2);
                    g.rt.call(ctx, at);
                    _exit(0); // it went on
                }
                close(pipes[1]);
                std::string said;
                char buffer[256];
                for (ssize_t n; (n = read(pipes[0], buffer, sizeof buffer)) > 0;) said.append(buffer, static_cast<std::size_t>(n));
                close(pipes[0]);
                int status = 0;
                waitpid(child, &status, 0);
                MHF_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 70); // Runtime::fatal
                MHF_CHECK(said.find("integer overflow exception at " + psprecomp::hex32(at) + " (" + psprecomp::hex32(sub ? kSub : kAdd) + ")") != std::string::npos);
            }
    MHF_CHECK(ends > 20);
}

std::uint32_t jal(std::uint32_t place) { return 3u << 26u | ((kCode + place * 4u) >> 2u & 0x03FFFFFFu); }
constexpr std::uint32_t kPush = 0x27BDFFF0u, kPop = 0x27BD0010u, kSaveRa = 0xAFBF0000u, kLoadRa = 0x8FBF0000u;

void test_exceptions() {
    // Three functions inside each other; the innermost calls an import that throws, or reads where no memory is.
    std::vector<std::uint32_t> words;
    const std::uint32_t frames = 3, size = 7;
    for (std::uint32_t i = 0; i < frames; ++i) words.insert(words.end(), {kPush, kSaveRa, jal((i + 1) * size), kNop, kLoadRa, kJrRa, kPop});
    words.insert(words.end(), {kPush, kSaveRa, 3u << 26u | 0x08900000u >> 2u, kNop, kLoadRa, kJrRa, kPop}); // the import's stub
    const auto outside = static_cast<std::uint32_t>(words.size());
    words.insert(words.end(), {0x8C020010u, kJrRa, kNop}); // lw $v0, 16($zero)
    recomp::ProgramInput input;
    input.imports.push_back({"TestLibrary", 1u, 0x08900000u});
    Guest g(words, {0, outside}, input);
    for (int i = 0; i < 3; ++i) {
        Context ctx = Guest::context();
        std::string what;
        try { g.rt.call(ctx, kCode); } catch (const std::runtime_error &e) { what = e.what(); }
        MHF_CHECK(what == "from the host" && ctx.gpr[29] == 0x09F00000u - 4 * 16);
        what.clear();
        try { g.rt.call(ctx, kCode + outside * 4u); } catch (const std::exception &e) { what = e.what(); }
        MHF_CHECK(what.find("outside PSP RAM") != std::string::npos);
    }
}

// A function with many calls whose callee returns to another call's place, as longjmp does, at two depths of itself.
void test_returns(std::uint32_t calls) {
    std::vector<std::uint32_t> words{kPush, kSaveRa};
    const std::uint32_t body = 2, callee = body + calls * 3u + 3u;
    for (std::uint32_t i = 0; i < calls; ++i) words.insert(words.end(), {jal(callee), 0x24040000u | i, 0x24420001u}); // jal; li $a0, i; $v0 += 1
    words.insert(words.end(), {kLoadRa, kJrRa, kPop});
    // The callee: when $a0 is 1 the return address becomes that of the last call; in the first round ($a1 = 0) call 0 runs all of it again.
    const auto last = kCode + (body + (calls - 1) * 3u + 2u) * 4u;
    words.insert(words.end(), {
        0x24030001u,                                   // li $v1, 1
        0x14830004u, kNop,                             // bne $a0, $v1, +4
        0x3C1F0000u | last >> 16u, 0x37FF0000u | (last & 0xFFFFu), // lui, ori $ra
        kNop,
        0x14800009u, kNop,                             // bnez $a0, out
        0x14A00007u, kNop,                             // bnez $a1, out
        0x24050001u,                                   // li $a1, 1
        kPush, kSaveRa, jal(0), kNop,                  // the whole function once more
        kLoadRa, kJrRa, kPop});
    // out: is the jr $ra after the last; the branches above land on it with the stack as it was
    words.insert(words.end(), {kJrRa, kNop});
    // Fix the branch distances to the final jr.
    const auto out = static_cast<std::uint32_t>(words.size() - 2);
    for (const std::uint32_t at : {callee + 6u, callee + 8u}) words[at] = (words[at] & 0xFFFF0000u) | (out - (at + 1u));
    Guest g(words, {0});
    Context ctx = Guest::context();
    g.rt.call(ctx, kCode);
    // Each round: after call 0 and after the last call, two steps; two rounds.
    MHF_CHECK(ctx.gpr[2] == 4 && ctx.gpr[29] == 0x09F00000u && ctx.gpr[31] == kReturn);
    if (ctx.gpr[2] != 4) std::printf("  %u calls: %u\n", calls, ctx.gpr[2]);
}

// The interpreter's way through the same words: in a runtime that knows no recompiled code.
struct Reference {
    Runtime rt{{}};
    void run(Context &ctx, std::uint32_t address) { interpret_call(rt, ctx, address); }
};

// Every kind of branch, taken or not, forwards, in a loop and as a call, with a delay slot that likes to change what the branch
// asks for; half of them with patches, on or off. $k0 counts the way taken, $k1 the rounds of a loop.
void test_branches(std::uint32_t seed) {
    Random random{std::mt19937(seed)};
    const auto branch = [&]() -> std::uint32_t {
        const std::uint32_t rs = 1u + random() % 25u, rt = random() % 3u == 0 ? rs : random() % 26u, cc = random() % 8u;
        static constexpr std::uint32_t kPlain[] = {4, 5, 6, 7, 20, 21, 22, 23}, kRegimm[] = {0, 1, 2, 3, 16, 17, 18, 19};
        switch (random() % 4u) {
        case 0: { const auto op = kPlain[random() % 8u]; return op << 26u | rs << 21u | ((op & 3u) < 2 ? rt << 16u : 0u); }
        case 1: return 1u << 26u | rs << 21u | kRegimm[random() % 8u] << 16u;
        case 2: return 0x45000000u | random() % 4u << 16u;           // bc1f, bc1t, bc1fl, bc1tl
        default: return 0x49000000u | cc << 18u | random() % 4u << 16u; // bvf, bvt, bvfl, bvtl
        }
    };
    const auto slot = [&](std::uint32_t b) {
        for (;;) {
            const std::uint32_t r = random() % 2u != 0 ? b >> 21u & 31u : b >> 16u & 31u;
            std::uint32_t w = random.instruction();
            switch (random() % 6u) { // a register of the branch, the FPU's condition
            case 0: w = 0x24000000u | r << 21u | r << 16u | (random() & 0xFFFFu); break;
            case 1: w = 0x0000002Au | random() % 26u << 21u | random() % 26u << 16u | r << 11u; break;
            case 2: w = 0x46000032u | random() % 32u << 16u | random() % 32u << 11u; break;
            default: break;
            }
            const std::uint32_t op = w >> 26u;
            if (op >= 0x20u && op != 0x34u && op != 0x37u && op != 0x3Fu) continue; // memory: test_instructions
            if (psprecomp::decode_allegrex(w).kind == K::MulS) continue;            // a rule of its own there
            const auto kept = [](std::uint32_t reg) { return reg == 26u || reg == 27u || reg >= 29u; };
            if (!kept(w >> 16u & 31u) && !kept(w >> 11u & 31u)) return w;
        }
    };
    constexpr std::uint32_t kCount = 0x275A0001u, kCountFar = 0x275A0100u; // $k0 += 1, += 256
    std::vector<std::uint32_t> words, entries, jumps;                       // jumps: the register of a jalr, 0
    recomp::ProgramInput input;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> on; // what a patch that is on makes of a word
    std::vector<std::string> names;
    for (int i = 0; i < 4000; ++i) {
        const auto e = static_cast<std::uint32_t>(words.size());
        std::uint32_t b = branch(), jump = 0;
        const bool link = b >> 26u == 1u && (b >> 20u & 1u) != 0;
        const std::uint32_t shape = random() % 4u, s1 = slot(b), s2 = slot(b);
        entries.push_back(e);
        if (link || shape == 3) { // a call of words 8 on
            if (!link) jump = 1u + random() % 25u, b = jump << 21u | 31u << 11u | 9u;
            else b |= 6u;
            words.insert(words.end(), {0x03E0F021u, b, jump != 0 ? slot(b) : s1, kCount, 0x03C0F821u, kJrRa, kNop, kNop, kCountFar, kJrRa, s2});
            entries.push_back(e + 8);
            jumps.insert(jumps.end(), {jump, 0u});
            continue;
        }
        if (shape == 1) { // a loop
            words.insert(words.end(), {0x277BFFFFu, 0x1B600005u, s2, b | 0xFFFCu, s1, kCount, kNop, kCountFar, kJrRa, kNop});
        } else {
            words.insert(words.end(), {b | 4u, s1, kCount, 0x10000002u, kNop, kCountFar, kJrRa, s2});
            const std::string name = std::to_string(i);
            const bool always = recomp::is_unconditional_branch(psprecomp::decode_allegrex(b));
            const auto kind = psprecomp::decode_allegrex(b).kind;
            const bool likely = kind == K::Beql || kind == K::Bnel || kind == K::Blezl || kind == K::Bgtzl || kind == K::Bltzl || kind == K::Bgezl ||
                                kind == K::Bc1fl || kind == K::Bc1tl || kind == K::Bvfl || kind == K::Bvtl;
            if (!always && random() % 2u != 0) {
                recomp::InstructionPatch p;
                p.name = "never" + name;
                p.kind = recomp::InstructionPatch::Kind::Never;
                input.patches[kCode + e * 4u] = p;
                if (random() % 2u != 0) names.push_back(p.name), on.emplace_back(e, (likely ? 0x54000000u : 0x14000000u) | 4u); // bne(l) $0, $0
            }
            if (const std::uint32_t op = s1 >> 26u; op >= 8u && op <= 14u && random() % 4u != 0) {
                recomp::InstructionPatch p;
                p.name = "first" + name;
                p.immediate = 0x7123;
                p.alternatives.push_back({"second" + name, static_cast<std::uint16_t>(0x9ABC)});
                input.patches[kCode + e * 4u + 4u] = p;
                const bool first = random() % 2u != 0, second = random() % 2u != 0;
                if (first) names.push_back("first" + name);
                if (second) names.push_back("second" + name);
                if (first || second) on.emplace_back(e + 1, (s1 & 0xFFFF0000u) | (first ? 0x7123u : 0x9ABCu));
            }
        }
        jumps.push_back(0u);
    }
    Guest g(words, entries, input);
    MHF_CHECK(g.interpreted.empty());
    for (const auto &n : names) g.rt.enable_patch(n);
    Reference reference;
    Guest::write(reference.rt, kCode, words);
    for (const auto &[at, word] : on) reference.rt.memory().store32(kCode + at * 4u, word);
    int different = 0;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        for (int n = 0; n < 6; ++n) {
            Context a = Guest::context();
            random.fill(a);
            a.gpr[29] = 0x09F00000u, a.gpr[31] = kReturn;
            a.gpr[26] = 0, a.gpr[27] = 1u + random() % 4u;
            if (jumps[i] != 0) a.gpr[jumps[i]] = kCode + (entries[i] + 8u) * 4u;
            Context b = a;
            reference.run(a, kCode + entries[i] * 4u);
            g.rt.call(b, kCode + entries[i] * 4u);
            if (!same_registers(a, b) && ++different <= 12)
                std::printf("  the program at %u differs: %08X %08X\n", entries[i], words[entries[i]], words[entries[i] + 1]);
        }
    }
    std::printf("%zu programs of branches, %zu patches on, %d different\n", entries.size(), names.size(), different);
    MHF_CHECK(different == 0);
}

// A switch through a table, and what the table holds when the game changed it after it was recompiled: another place in the
// function, one the analysis did not find, another function.
void test_jump_table() {
    constexpr std::uint32_t kTable = 0x08A00000u, kCases = 5;
    std::vector<std::uint32_t> words{
        0x2C880005u, 0x11000000u, 0x00044080u, // sltiu $t0, $a0, 5; beqz $t0, default; sll $t0, $a0, 2
        0x3C090000u | kTable >> 16u, 0x01284821u, 0x8D290000u | (kTable & 0xFFFFu), // lui $t1; addu $t1, $t1, $t0; lw $t1, table($t1)
        0x01200008u, 0x24420100u};             // jr $t1; $v0 += 256
    std::vector<std::uint32_t> table;
    for (std::uint32_t i = 0; i < kCases; ++i) {
        table.push_back(kCode + static_cast<std::uint32_t>(words.size()) * 4u);
        words.insert(words.end(), {0x24420000u | (i + 1u), 0x24420010u, kJrRa, kNop});
    }
    words[1] |= static_cast<std::uint32_t>(words.size()) - 2u;
    words.insert(words.end(), {0x24421000u, kJrRa, kNop}); // default
    const auto other = static_cast<std::uint32_t>(words.size());
    words.insert(words.end(), {0x24422000u, kJrRa, kNop});
    recomp::ProgramInput input;
    input.data = {{kTable, kTable + kCases * 4u}};
    // The table must be there when the code is analyzed, which is in Guest: so a part of the code's words, far behind.
    const std::uint32_t place = (kTable - kCode) / 4u;
    auto all = words;
    all.resize(place, kNop);
    all.insert(all.end(), table.begin(), table.end());
    Guest g(all, {0, other}, input);
    Reference reference;
    Guest::write(reference.rt, kCode, all);
    const std::uint32_t changed[] = {table[3], table[0] + 4u, kCode + other * 4u};
    for (std::size_t round = 0; round <= std::size(changed); ++round) {
        if (round > 0) for (Runtime *rt : {&g.rt, &reference.rt}) rt->memory().store32(kTable + 4u, changed[round - 1]);
        for (std::uint32_t x = 0; x < kCases + 3u; ++x) {
            Context a = Guest::context();
            a.gpr[4] = x == kCases + 2u ? 0xFFFFFFFFu : x;
            Context b = a;
            reference.run(a, kCode);
            g.rt.call(b, kCode);
            MHF_CHECK(same_registers(a, b));
            if (round == 0) MHF_CHECK(b.gpr[2] == (x < kCases ? 0x100u + 0x10u + x + 1u : 0x1000u));
        }
    }
}

// The executable calls into overlays that take each other's place, and they jump back into it and into a third one.
void test_overlays() {
    constexpr std::uint32_t kPlace = 0x09100000u, kThird = 0x09200000u;
    const auto j = [](std::uint32_t address) { return 2u << 26u | (address >> 2u & 0x03FFFFFFu); };
    const auto call = [](std::uint32_t address) { return 3u << 26u | (address >> 2u & 0x03FFFFFFu); };
    const std::vector<std::uint32_t> executable{
        kPush, kSaveRa, call(kPlace), kNop, 0x0080F809u, kNop, kLoadRa, kJrRa, kPop, // a known address, then jalr $a0
        0x24420001u, kJrRa, kNop};                                                    // word 9: $v0 += 1
    const std::vector<std::uint32_t> first{0x24420010u, j(kCode + 36u), kNop};       // to word 9 at its end
    const std::vector<std::uint32_t> second{0x24420100u, 0x3C080000u | kThird >> 16u, 0x01000008u, kNop}; // jr $t0
    const std::vector<std::uint32_t> third{0x24421000u, kJrRa, kNop};
    psprecomp::GuestMemory memory(64u << 20u);
    std::vector<direct::Code> code;
    const auto add = [&](const std::vector<std::uint32_t> &words, std::uint32_t at, std::int32_t id, std::vector<std::uint32_t> entries) {
        for (std::uint32_t i = 0; i < words.size(); ++i) memory.store32(at + i * 4u, words[i]);
        recomp::ProgramInput input;
        input.memory = &memory;
        input.code = {{at, at + static_cast<std::uint32_t>(words.size()) * 4u}};
        input.extra_entries = std::move(entries);
        recomp::EmitOptions o;
        o.program_name = "part" + std::to_string(id);
        o.code_start = at;
        o.code_end = input.code[0].end;
        o.overlay_id = id;
        auto c = direct::translate(input, recomp::analyze(input), o, {});
        MHF_CHECK(c.has_value() && c->interpreted.empty());
        code.push_back(std::move(*c));
    };
    add(executable, kCode, -1, {kCode, kCode + 36u});
    add(first, kPlace, 1, {kPlace});
    add(second, kPlace, 2, {kPlace});
    add(third, kThird, 3, {kThird});
    direct::Image image;
    MHF_CHECK(image.load(std::move(code), 64u << 20u));
    Runtime rt{{}};
    rt.add_program(*image.programs()[0]);
    for (std::size_t i = 1; i < 4; ++i) rt.add_overlay(*image.programs()[i]);
    MHF_CHECK(rt.activate_overlay(3));
    for (int round = 0; round < 3; ++round) {
        for (const std::int32_t id : {1, 2}) {
            MHF_CHECK(rt.activate_overlay(id));
            Guest::write(rt, kPlace, id == 1 ? first : second);
            Context ctx = Guest::context();
            ctx.gpr[4] = kPlace;
            rt.call(ctx, kCode);
            MHF_CHECK(ctx.gpr[2] == (id == 1 ? 0x22u : 0x2200u) && ctx.gpr[29] == 0x09F00000u && ctx.gpr[31] == kReturn);
        }
    }
}

// The same from one program into another and back, called from inside the first: three on the way at most, whatever the number.
void test_endless_jumps_between_programs() {
    constexpr std::uint32_t kOther = 0x09100000u;
    const std::vector<std::uint32_t> ping{0x10800007u, 0x2484FFFFu, 0x00A04021u, 0x00C02821u, 0x01003021u, 0x01000008u, kPop, kNop, kJrRa, kNop};
    std::vector<std::uint32_t> main = ping;
    main.insert(main.end(), {kPush, kSaveRa, jal(0), kNop, 0x24420001u, kLoadRa, kJrRa, kPop}); // word 10: calls word 0, $v0 += 1
    psprecomp::GuestMemory memory(64u << 20u);
    std::vector<direct::Code> code;
    for (const std::int32_t id : {-1, 1}) {
        const auto &words = id < 0 ? main : ping;
        const std::uint32_t at = id < 0 ? kCode : kOther;
        for (std::uint32_t i = 0; i < words.size(); ++i) memory.store32(at + i * 4u, words[i]);
        recomp::ProgramInput input;
        input.memory = &memory;
        input.code = {{at, at + static_cast<std::uint32_t>(words.size()) * 4u}};
        input.extra_entries = {at};
        if (id < 0) input.extra_entries.push_back(at + 40u);
        recomp::EmitOptions o;
        o.program_name = id < 0 ? "main" : "other";
        o.code_start = at;
        o.code_end = input.code[0].end;
        o.overlay_id = id;
        code.push_back(*direct::translate(input, recomp::analyze(input), o, {}));
    }
    direct::Image image;
    MHF_CHECK(image.load(std::move(code), 64u << 20u));
    Runtime rt{{}};
    rt.add_program(*image.programs()[0]);
    rt.add_overlay(*image.programs()[1]);
    MHF_CHECK(rt.activate_overlay(1));
    std::fflush(nullptr);
    const pid_t child = fork();
    if (child == 0) {
        const rlimit small{512u << 10u, 512u << 10u};
        setrlimit(RLIMIT_STACK, &small);
        // Registers the host's functions must find again, and an odd number of jumps so that it ends in the other program too.
        for (const std::uint32_t jumps : {1000000u, 1000001u}) {
            Context ctx = Guest::context();
            ctx.gpr[4] = jumps, ctx.gpr[5] = kOther, ctx.gpr[6] = kCode;
            ctx.gpr[29] = 0x08F00000u;
            rt.call(ctx, kCode + 40u);
            if (ctx.gpr[4] != 0xFFFFFFFFu || ctx.gpr[2] != 1u) _exit(1);
        }
        _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    MHF_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    if (!WIFEXITED(status)) std::printf("  ended by signal %d\n", WTERMSIG(status));
}

// Two functions that end by jumping into each other through a register, a million times: the host's stack must not grow. Once
// as the analysis knows such an end (the stack given back in the delay slot), once as a jump it cannot tell.
void test_endless_jumps() {
    for (const std::uint32_t slot : {kPop, kNop}) {
        std::vector<std::uint32_t> words;
        for (int i = 0; i < 2; ++i) // $a0 down to 0; the other's address is in $a1 and changes places with $a2
            words.insert(words.end(), {0x10800006u, 0x2484FFFFu, 0x00A04021u, 0x00C02821u, 0x01003021u, 0x01000008u, slot, kNop, kJrRa, kNop});
        for (const std::uint32_t at : {0u, 10u}) words[at] = 0x10800007u;
        Guest g(words, {0, 10});
        MHF_CHECK(g.interpreted.empty());
        std::fflush(nullptr);
        const pid_t child = fork();
        if (child == 0) {
            const rlimit small{512u << 10u, 512u << 10u};
            setrlimit(RLIMIT_STACK, &small);
            Context ctx = Guest::context();
            ctx.gpr[4] = 1000000, ctx.gpr[5] = kCode + 40u, ctx.gpr[6] = kCode;
            ctx.gpr[29] = 0x09F00000u;
            g.rt.call(ctx, kCode);
            _exit(ctx.gpr[4] == 0xFFFFFFFFu ? 0 : 1);
        }
        int status = 0;
        waitpid(child, &status, 0);
        MHF_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        if (!WIFEXITED(status)) std::printf("  ended by signal %d\n", WTERMSIG(status));
    }
}

// Whichever allocation fails, the loader says so and nothing stays behind that keeps the next try from working.
void test_no_memory() {
    Guest g({kPush, kSaveRa, jal(7), kNop, kLoadRa, kJrRa, kPop, kJrRa, kNop}, {0});
    for (const bool on : {false, true}) {
        long tries = 0;
        for (bool done = false; !done; ++tries) {
            direct::Image image;
            module::Result r;
            bool escaped = false;
            g_fail_on = on;
            g_fail_at = tries + 1;
            try {
                r = image.load(g.file, kExpected, 64u << 20u);
            } catch (...) {
                escaped = true;
            }
            done = g_fail_at > 0 && !(on && !r);
            g_fail_at = 0;
            MHF_CHECK(!escaped);
            MHF_CHECK(done ? static_cast<bool>(r) : r.problem == Problem::System && r.message == "out of memory");
            if (!r) MHF_CHECK(image.load(g.file, kExpected, 64u << 20u));
        }
        MHF_CHECK(tries > 20);
    }
}

void test_refused() {
    Guest g({0x24020007u, kJrRa, kNop}, {0});
    const auto &good = g.file;
    const auto problem = [](std::span<const char> file, const module::Expected &e = kExpected) {
        direct::Image image;
        return image.load(file, e, 64u << 20u).problem;
    };
    MHF_CHECK(problem(good) == Problem::None);
    MHF_CHECK(problem(good, {"other", "TEST00001", "0123"}) == Problem::OtherVersion);
    MHF_CHECK(problem(good, {"", "TEST00001", "0123"}) == Problem::OtherVersion);
    MHF_CHECK(problem(good, {"version", "TEST00002", "0123"}) == Problem::OtherDisc);
    MHF_CHECK(problem(good, {"version", "TEST00001", "0124"}) == Problem::OtherExecutable);
    MHF_CHECK(problem(good, {"version", "TEST00001", ""}) == Problem::OtherExecutable);
    MHF_CHECK(problem({}) == Problem::Damaged);
    for (std::size_t n = 0; n < good.size(); ++n) MHF_CHECK(problem({good.data(), n}) == Problem::Damaged);
    auto file = good;
    for (std::size_t i = 0; i < good.size(); ++i) {
        file[i] = static_cast<char>(file[i] ^ 0x20);
        MHF_CHECK(problem(file) == Problem::Damaged);
        file[i] = good[i];
    }
}

// Every page of the image as the kernel has it: none both writable and executable, the code executable, and all of it there.
void test_pages() {
    Guest g({0x24020007u, kJrRa, kNop}, {0});
    const auto memory = g.image->memory();
    const auto first = reinterpret_cast<std::uint64_t>(memory.data()), last = first + memory.size();
    const auto code = reinterpret_cast<std::uint64_t>(g.image->programs()[0]->functions[0].function);
    std::uint64_t seen = 0;
    bool runs = false;
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) {
        unsigned long long from = 0, to = 0;
        char may[5]{};
        if (std::sscanf(line.c_str(), "%llx-%llx %4s", &from, &to, may) != 3 || to <= first || from >= last) continue;
        seen += std::min<std::uint64_t>(to, last) - std::max<std::uint64_t>(from, first);
        MHF_CHECK(may[1] != 'w'); // once loaded nothing of it is written again
        if (code >= from && code < to) runs = may[2] == 'x';
        else MHF_CHECK(may[2] != 'x');
    }
    MHF_CHECK(seen == memory.size() && runs);
}

} // namespace

int main() {
    test_instructions();
    test_overflow();
    test_exceptions();
    test_returns(5);
    test_returns(60); // more than the C++ emitter resumes by itself
    for (const std::uint32_t seed : {1u, 2u, 3u}) test_branches(seed);
    test_jump_table();
    test_overlays();
    test_endless_jumps();
    test_endless_jumps_between_programs();
    test_no_memory();
    test_refused();
    test_pages();
    return mhf::test::finish("direct_code");
}
