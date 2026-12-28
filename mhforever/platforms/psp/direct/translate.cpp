#include "translate.hpp"

#include "function_writer.hpp"

#include <pthread.h>

#include <algorithm>
#include <exception>
#include <iterator>
#include <map>
#include <mutex>
#include <unordered_map>

namespace mhf::psp::direct {
namespace {

void put(std::vector<std::uint8_t> &code, std::initializer_list<unsigned> bytes) {
    for (const auto b : bytes) code.push_back(static_cast<std::uint8_t>(b));
}
void put32(std::vector<std::uint8_t> &code, std::uint32_t w) {
    for (int i = 0; i < 4; ++i) code.push_back(static_cast<std::uint8_t>(w >> (8 * i)));
}
void set32(std::vector<std::uint8_t> &code, std::size_t at, std::uint32_t w) {
    for (std::size_t i = 0; i < 4; ++i) code[at + i] = static_cast<std::uint8_t>(w >> (8 * i));
}
std::uint32_t size32(const std::vector<std::uint8_t> &code) { return static_cast<std::uint32_t>(code.size()); }
constexpr std::uint32_t slot(Helper h) { return kHelpers + static_cast<std::uint32_t>(h) * 8u; }
// The distance to the table from the end of a four-byte field that comes next.
std::uint32_t to_table(const std::vector<std::uint8_t> &code) { return 0u - kTableSpace - (size32(code) + 4u); }

struct Stubs {
    std::uint32_t at[static_cast<std::size_t>(Helper::Count)]{};
};

// A function's end in a jump to an address, its own frame already gone. Guest code may go from function to function like this
// for ever, so nothing may stay on the host's stack: a function of this program is jumped to, past the way in; for another
// program's, whose way in saves the same registers again, this program's is left first when the function was called by it.
void write_jump(std::vector<std::uint8_t> &c, std::uint32_t way_back) {
    put(c, {0x48, 0x83, 0xEC, kFrame});                                        // sub rsp, kFrame: as every function, for exceptions
    put(c, {0x4C, 0x89, 0xE7, 0x48, 0x8D, 0x73, 0x80, 0x4C, 0x89, 0xF9});      // rdi = r12, rsi = rbx - 128, rcx = r15
    put(c, {0x41, 0xFF, 0x97}); put32(c, slot(Helper::Jump));                  // call [r15 + Jump]: rax where to, edx a JumpKind
    put(c, {0x48, 0x83, 0xC4, kFrame});                                        // add rsp, kFrame
    put(c, {0x4C, 0x89, 0xE7, 0x48, 0x8D, 0x73, 0x80});                        // rdi = r12, rsi = rbx - 128
    put(c, {0x85, 0xD2, 0x74, 33});                                            // test edx, edx; jz to the ret
    static_assert(static_cast<int>(JumpKind::Done) == 0 && static_cast<int>(JumpKind::Inside) == 1);
    put(c, {0x83, 0xFA, 0x01, 0x74, 26});                                      // cmp edx, 1; je to the jmp
    put(c, {0x48, 0x8D, 0x0D}); put32(c, way_back - (size32(c) + 4u));         // lea rcx, [rip + way_back]
    put(c, {0x48, 0x39, 0x0C, 0x24, 0x75, 13});                                // cmp [rsp], rcx; jne to the jmp
    put(c, {0x48, 0x83, 0xC4, 24});                                            // add rsp, 24: the return address and the way in's 16
    put(c, {0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5B});            // pop r15, r14, r13, r12, rbx
    put(c, {0xFF, 0xE0});                                                      // jmp rax
    put(c, {0xC3});                                                            // ret
}

// What comes before the functions: the way in and a stub for every helper.
Stubs write_start(Code &result) {
    auto &c = result.code;
    // The way in, rax the function: saves what the caller expects kept, loads the code's registers, calls.
    put(c, {0x53, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57}); // push rbx, r12, r13, r14, r15
    put(c, {0x48, 0x83, 0xEC, 0x10, 0x48, 0x89, 0x04, 0x24});       // sub rsp, 16; mov [rsp], rax
    put(c, {0x49, 0x89, 0xFC, 0x48, 0x8D, 0x9E}); put32(c, 128);    // mov r12, rdi; lea rbx, [rsi + 128]
    put(c, {0x4C, 0x8D, 0x3D}); put32(c, to_table(c));              // lea r15, [rip + table]
    put(c, {0x41, 0xFF, 0x97}); put32(c, slot(Helper::Enter));      // call [r15 + Enter]
    put(c, {0x49, 0x89, 0xC6, 0x49, 0x89, 0xD5});                   // mov r14, rax; mov r13, rdx
    put(c, {0xFF, 0x14, 0x24});                                     // call [rsp]
    const std::uint32_t way_back = size32(c);
    put(c, {0x48, 0x83, 0xC4, 0x10});                               // add rsp, 16
    put(c, {0x41, 0x5F, 0x41, 0x5E, 0x41, 0x5D, 0x41, 0x5C, 0x5B, 0xC3});
    while (c.size() % 16 != 0) c.push_back(0xCC);
    result.enter_size = size32(c);
    // The arguments all calls share. As a jump, so the helper returns to the function's own code.
    Stubs stubs;
    for (std::uint32_t h = 1; h < static_cast<std::uint32_t>(Helper::Count); ++h) {
        stubs.at[h] = size32(c);
        if (static_cast<Helper>(h) == Helper::Jump) {
            write_jump(c, way_back);
            continue;
        }
        if (static_cast<Helper>(h) >= Helper::Load8) put(c, {0x4C, 0x89, 0xF7, 0x89, 0xC6, 0x89, 0xCA}); // rdi = r14, esi = eax, edx = ecx
        else put(c, {0x4C, 0x89, 0xE7, 0x48, 0x8D, 0x73, 0x80, 0x4C, 0x89, 0xF9}); // rdi = r12, rsi = rbx - 128, rcx = r15
        put(c, {0x41, 0xFF, 0xA7}); put32(c, slot(static_cast<Helper>(h)));        // jmp [r15 + helper]
    }
    return stubs;
}

// Runs `work` on `count` threads, this one among them; fewer when the system gives no more.
void run_on(std::size_t count, const std::function<void()> &work) {
    std::vector<pthread_t> threads;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 1u << 20u); // a system's own choice may be as little as 64 KB (the PS5)
    for (std::size_t i = 1; i < count; ++i) {
        pthread_t t{};
        if (pthread_create(&t, &attributes, [](void *p) -> void * { (*static_cast<const std::function<void()> *>(p))(); return nullptr; },
                           const_cast<std::function<void()> *>(&work)) != 0) break;
        threads.push_back(t);
    }
    pthread_attr_destroy(&attributes);
    work();
    for (const auto t : threads) pthread_join(t, nullptr);
}

} // namespace

std::optional<Code> translate(const recomp::ProgramInput &input, const recomp::Analysis &analysis, const recomp::EmitOptions &program,
                              const TranslateOptions &options) {
    Code result;
    const Stubs stubs = write_start(result);
    result.name = program.program_name;
    result.entry = program.entry;
    result.gp = program.gp;
    result.code_start = program.code_start;
    result.code_end = program.code_end;
    result.overlay_id = program.overlay_id;

    std::vector<const recomp::Function *> functions;
    for (const auto &[entry, f] : analysis.functions) functions.push_back(&f);
    std::vector<FunctionCode> written(functions.size());
    std::atomic<std::size_t> next{0}, done{0};
    std::atomic<bool> stop{false};
    std::exception_ptr failure;
    std::mutex failure_lock;
    const std::function<void()> work = [&] {
        try {
            for (;;) {
                if (stop.load(std::memory_order_relaxed) || (options.cancel != nullptr && options.cancel->load(std::memory_order_relaxed))) return;
                const std::size_t i = next.fetch_add(1);
                if (i >= functions.size()) return;
                written[i] = write_function(input, analysis, *functions[i]);
                const std::size_t now = done.fetch_add(1) + 1;
                if (options.progress) options.progress(now);
            }
        } catch (...) {
            const std::lock_guard lock(failure_lock);
            if (!failure) failure = std::current_exception();
            stop = true;
        }
    };
    run_on(std::min<std::size_t>(std::max(1u, options.threads), functions.size() / 64 + 1), work);
    if (failure) std::rethrow_exception(failure);
    if (done.load() != functions.size()) return std::nullopt;

    // Together: places first, then the distances.
    auto &code = result.code;
    std::unordered_map<std::uint32_t, std::uint32_t> place;
    std::size_t total = code.size();
    for (std::size_t i = 0; i < functions.size(); ++i) {
        place[functions[i]->entry] = static_cast<std::uint32_t>(total);
        total += written[i].code.size();
    }
    std::unordered_map<std::uint32_t, std::uint32_t> word_numbers;
    std::map<std::string, std::uint32_t> name_numbers;
    const auto word_number = [&](std::uint32_t w) {
        const auto [it, fresh] = word_numbers.emplace(w, static_cast<std::uint32_t>(result.words.size()));
        if (fresh) result.words.push_back(w);
        return it->second;
    };
    const auto name_number = [&](const std::string &n) {
        const auto [it, fresh] = name_numbers.emplace(n, static_cast<std::uint32_t>(result.names.size()));
        if (fresh) result.names.push_back(n);
        return it->second;
    };
    code.reserve(total + (functions.size() + input.imports.size()) * 18u);
    for (std::size_t i = 0; i < functions.size(); ++i) {
        const FunctionCode f = std::move(written[i]);
        const std::uint32_t base = size32(code);
        code.insert(code.end(), f.code.begin(), f.code.end());
        for (const auto &fixup : f.fixups) {
            const std::uint32_t at = base + fixup.at;
            switch (fixup.kind) {
            case Fixup::Kind::Function: set32(code, at, place.at(fixup.value) - (at + 4u)); break;
            case Fixup::Kind::Stub: set32(code, at, stubs.at[fixup.value] - (at + 4u)); break;
            case Fixup::Kind::Word: set32(code, at, word_number(f.words[fixup.value])); break;
            case Fixup::Kind::Name: set32(code, at, name_number(f.names[fixup.value])); break;
            }
        }
        if (f.interpreted) result.interpreted.push_back(functions[i]->entry);
    }
    // What the program calls: lea rax, [function]; jmp the way in.
    std::map<std::uint32_t, std::uint32_t> callable;
    for (const auto *f : functions) {
        callable.emplace(f->entry, size32(code));
        put(code, {0x48, 0x8D, 0x05}); put32(code, place.at(f->entry) - (size32(code) + 4u));
        put(code, {0xE9}); put32(code, 0u - (size32(code) + 4u));
    }
    for (std::size_t i = 0; i < input.imports.size(); ++i) {
        const auto &imp = input.imports[i];
        result.imports.push_back({imp.library, imp.nid, imp.address});
        callable.emplace(imp.address, size32(code));
        put(code, {0xBA}); put32(code, static_cast<std::uint32_t>(i));  // mov edx, number
        put(code, {0x48, 0x8D, 0x0D}); put32(code, to_table(code));     // lea rcx, [rip + table]
        put(code, {0xFF, 0xA1}); put32(code, slot(Helper::CallImport)); // jmp [rcx + CallImport]
    }
    for (const auto &[address, offset] : callable) result.functions.push_back({address, offset});
    for (const auto &[address, patch] : input.patches)
        if (patch.kind == recomp::InstructionPatch::Kind::Call) result.call_patches.push_back({address, name_number(patch.name)});
    // As in recomp/emitter.cpp: functions with code outside their own stretch.
    for (auto f = analysis.functions.begin(); f != analysis.functions.end(); ++f) {
        const auto &body = f->second.instructions;
        const auto after = std::next(f);
        for (auto at = body.begin(); at != body.end();) {
            if (*at >= f->first && (after == analysis.functions.end() || *at < after->first)) { ++at; continue; }
            const std::uint32_t first = *at;
            std::uint32_t last = first;
            while (++at != body.end() && *at == last + 4u) last = *at;
            result.reach.push_back({f->first, first, last});
        }
    }
    return result;
}

} // namespace mhf::psp::direct
