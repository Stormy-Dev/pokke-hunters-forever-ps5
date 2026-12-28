#include "programs.hpp"

#include "mini_toml.hpp"

#include "psprecomp/common.hpp"
#include "psprecomp/decoder.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <utility>

namespace fs = std::filesystem;

namespace mhf::psp::recomp {
namespace {

constexpr std::uint32_t kShfAlloc = 0x2u;
constexpr std::uint32_t kShfExec = 0x4u;
constexpr std::uint32_t kShtNobits = 8u;

std::string identifier_for(const std::string &prefix, const std::string &file_name) {
    std::string stem = fs::path(file_name).stem().string();
    for (char &c : stem) {
        if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
    }
    return prefix + "_ovl_" + stem;
}

// In a region shared by several overlays, an address taken from elsewhere only makes sense in the overlay where it
// starts a function: a stack-frame prologue, or the instruction right after a return and its delay slot.
// `after_jump` also takes what follows a jump, where a function that ends by calling another one stops; a word of data may
// as well be a case of some switch there, so only an address that code uses gets that.
bool plausible_function_start(const OverlayModule &o, std::uint32_t address, bool after_jump = false) {
    auto word = [&](std::uint32_t a) -> std::uint32_t {
        if (a < o.load_address + 64u || a + 4u > o.load_address + o.bytes.size()) return 0xFFFFFFFFu;
        std::uint32_t w = 0;
        std::memcpy(&w, o.bytes.data() + (a - o.load_address), 4);
        return w;
    };
    const std::uint32_t first = word(address);
    if ((first & 0xFFFF8000u) == 0x27BD8000u) return true;   // addiu $sp, $sp, -N
    const std::uint32_t before = word(address - 8u);
    if (before == 0x03E00008u) return true;                    // jr $ra; <delay slot>; here
    if (after_jump && before != 0xFFFFFFFFu && before >> 26u == 2u) return true; // j <somewhere>; <delay slot>; here
    return false;
}

} // namespace

OverlayModule make_overlay(const std::string &prefix, const std::string &file_name, std::uint32_t load_address, std::uint32_t text_size,
                           std::uint32_t data_size, std::vector<std::uint8_t> bytes) {
    OverlayModule o;
    o.file_name = file_name;
    o.identifier = identifier_for(prefix, file_name);
    o.load_address = load_address;
    o.bytes = std::move(bytes);
    if (o.bytes.size() < 64 + static_cast<std::size_t>(text_size) + data_size || std::memcmp(o.bytes.data(), "MWo3", 4) != 0) {
        throw std::runtime_error("malformed overlay " + o.file_name);
    }
    std::memcpy(&o.overlay_id, o.bytes.data() + 4, 4);
    // Code is not confined to the declared text size (static constructors follow the data), so the whole
    // image after the header is both a code range and a data range; seeds decide what gets decoded.
    const std::uint32_t image_start = o.load_address + 64u;
    const std::uint32_t image_end = o.load_address + static_cast<std::uint32_t>(o.bytes.size());
    o.input.code.push_back({image_start, image_end});
    o.input.data.push_back({image_start, image_end});
    // Static initializers are entries for sure.
    std::uint32_t init_start = 0, init_end = 0;
    std::memcpy(&init_start, o.bytes.data() + 24, 4);
    std::memcpy(&init_end, o.bytes.data() + 28, 4);
    for (std::uint32_t a = init_start; a + 4 <= init_end && a >= o.load_address &&
                                      a + 4 <= image_end; a += 4) {
        std::uint32_t constructor = 0;
        std::memcpy(&constructor, o.bytes.data() + (a - o.load_address), 4);
        if (constructor != 0) o.input.extra_entries.push_back(constructor);
    }
    return o;
}

std::vector<OverlayModule> load_overlays(const fs::path &manifest, const std::string &prefix) {
    const auto doc = toml::parse_file(manifest);
    std::vector<OverlayModule> result;
    const auto it = doc.table_arrays.find("overlay");
    if (it == doc.table_arrays.end()) {
        return result;
    }
    for (const auto &entry : it->second) {
        const auto number = [&](const char *key) { return static_cast<std::uint32_t>(toml::to_integer(toml::get(entry, key).value_or("0"))); };
        const std::string file_name = toml::get(entry, "name").value_or("");
        std::ifstream in(manifest.parent_path() / file_name, std::ios::binary);
        if (!in) {
            throw std::runtime_error("cannot open overlay " + file_name);
        }
        result.push_back(make_overlay(prefix, file_name, number("load_address"), number("text_size"), number("data_size"),
                                      {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()}));
    }
    return result;
}

Executable load_executable(const psprecomp::Elf32Image &elf, psprecomp::GuestMemory &memory) {
    if (elf.is_psp_prx()) {
        throw std::runtime_error("relocatable PRX modules are not supported yet; build a static ELF");
    }
    elf.load_into(memory, 0u);
    const auto module = elf.find_module_info(memory, 0u);
    if (!module) {
        throw std::runtime_error("no sceModuleInfo found");
    }

    Executable result;
    result.entry = elf.entry();
    result.gp = module->gp;
    ProgramInput &input = result.input;
    input.memory = &memory;
    for (const auto &s : elf.sections()) {
        if ((s.flags & kShfAlloc) == 0 || s.size == 0 || s.address == 0) {
            continue;
        }
        if ((s.flags & kShfExec) != 0) {
            if (s.name != ".sceStub.text") {
                input.code.push_back({s.address, s.address + s.size});
            }
        } else if (s.type != kShtNobits) {
            input.data.push_back({s.address, s.address + s.size});
        }
    }
    for (const auto &imp : elf.scan_imports(memory, *module)) {
        input.imports.push_back({imp.library, imp.nid, imp.stub_address});
    }
    input.extra_entries.push_back(elf.entry());
    return result;
}

std::map<std::uint32_t, std::string> hook_entries(const toml::Document &symbols, const std::vector<std::string> &names) {
    std::map<std::uint32_t, std::string> result;
    const auto functions = symbols.tables.find("functions");
    for (const auto &hook : names) {
        const auto value = functions != symbols.tables.end() ? toml::get(functions->second, hook) : std::nullopt;
        if (!value) {
            throw std::runtime_error("symbol " + hook + " not found in the region map");
        }
        result[static_cast<std::uint32_t>(toml::to_integer(*value))] = hook;
    }
    return result;
}

bool emit_programs(Programs &programs, const Emit &emit, const std::function<bool(std::size_t done, std::size_t total)> &step) {
    ProgramInput &input = programs.executable.input;
    std::vector<OverlayModule> &overlays = programs.overlays;
    psprecomp::GuestMemory &memory = programs.memory;
    const std::string &name = programs.name;
    for (auto &o : overlays) {
        o.input.memory = &memory;
        o.input.imports = {};
        o.input.hooks = input.hooks;
    }
    // Instruction patches (region map [patches], docs/04-recompiler.md §6), each in the module it names.
    // Two Immediate patches of one instruction become alternatives; any other pair at one address is refused.
    const auto add_patch = [](std::map<std::uint32_t, InstructionPatch> &into, const RegionPatch &p) {
        const auto [it, fresh] = into.emplace(p.address, p.patch);
        if (fresh) return;
        if (it->second.kind != InstructionPatch::Kind::Immediate || p.patch.kind != InstructionPatch::Kind::Immediate) {
            throw std::runtime_error("patch " + p.patch.name + ": " + it->second.name + " is at " +
                                     psprecomp::hex32(p.address) + " too");
        }
        it->second.alternatives.emplace_back(p.patch.name, p.patch.immediate);
    };
    for (const auto &p : programs.patches) {
        if (p.module == "executable") {
            add_patch(input.patches, p);
            continue;
        }
        const auto o = std::find_if(overlays.begin(), overlays.end(),
                                    [&](const OverlayModule &m) { return m.file_name == p.module; });
        if (o == overlays.end()) {
            throw std::runtime_error("patch " + p.patch.name + ": no module " + p.module);
        }
        add_patch(o->input.patches, p);
    }
    // Guarded words (region map [guards]), each in the module it names.
    for (const auto &g : programs.guards) {
        ProgramInput *target = &input;
        if (g.module != "executable") {
            const auto o = std::find_if(overlays.begin(), overlays.end(),
                                        [&](const OverlayModule &m) { return m.file_name == g.module; });
            if (o == overlays.end()) throw std::runtime_error("guard: no module " + g.module);
            target = &o->input;
        }
        target->guards.insert(g.addresses.begin(), g.addresses.end());
    }
    // A patch must land on a recompiled instruction of the kind it changes (the module's bytes are in memory).
    auto check_patches = [&](const ProgramInput &module_input, const Analysis &analysis) {
        for (const auto &[address, patch] : module_input.patches) {
            const bool emitted = std::any_of(analysis.functions.begin(), analysis.functions.end(),
                                             [&](const auto &f) { return f.second.instructions.contains(address); });
            if (!emitted) {
                throw std::runtime_error("patch " + patch.name + ": no recompiled instruction at " +
                                         psprecomp::hex32(address));
            }
            const auto d = psprecomp::decode_allegrex(memory.load32(address));
            if (const auto why = patch_mismatch(d, patch); !why.empty()) {
                throw std::runtime_error("patch " + patch.name + " at " + psprecomp::hex32(address) + ": " + why);
            }
            // A Skip patch returns before the function's first instruction: only there.
            if (patch.kind == InstructionPatch::Kind::Skip && !analysis.functions.contains(address)) {
                throw std::runtime_error("patch " + patch.name + " at " + psprecomp::hex32(address) +
                                         ": not the entry of a recompiled function");
            }
            // A delay slot is emitted inside its branch, where a call patch would not run.
            if (patch.kind == InstructionPatch::Kind::Call) {
                const auto before = psprecomp::decode_allegrex(memory.load32(address - 4u));
                const bool after_transfer = before.has_delay_slot() || before.kind == psprecomp::OpcodeKind::Jr ||
                                            before.kind == psprecomp::OpcodeKind::Jalr;
                const bool same_body = std::any_of(analysis.functions.begin(), analysis.functions.end(), [&](const auto &f) {
                    return f.second.instructions.contains(address) && f.second.instructions.contains(address - 4u);
                });
                if (after_transfer && same_body) {
                    throw std::runtime_error("patch " + patch.name + " at " + psprecomp::hex32(address) +
                                             ": in a delay slot");
                }
            }
        }
    };
    auto route = [&](std::uint32_t target, bool from_main) {
        if (in_ranges(input.code, target)) {
            if (!from_main) input.extra_entries.push_back(target);
            return;
        }
        for (auto &o : overlays) {
            if (in_ranges(o.input.code, target) && plausible_function_start(o, target, true)) {
                o.input.weak_entries.push_back(target);
            }
        }
    };
    // A function's address that one module's code builds and that lies in another (a task the executable starts in
    // an overlay): a seed only where a function can start.
    OverlayModule main_module; // the executable, as plausible_function_start wants a module
    main_module.load_address = (input.code.empty() ? 0u : input.code.front().start) - 64u;
    for (const auto &range : input.code) {
        main_module.bytes.resize(range.end - main_module.load_address);
        std::vector<std::uint8_t> bytes(range.end - range.start);
        memory.copy_out(range.start, bytes);
        std::copy(bytes.begin(), bytes.end(), main_module.bytes.begin() + (range.start - main_module.load_address));
    }
    auto route_pointer = [&](std::uint32_t target) {
        if (in_ranges(input.code, target)) {
            if (plausible_function_start(main_module, target, true)) input.weak_entries.push_back(target);
            return;
        }
        for (auto &o : overlays) {
            if (in_ranges(o.input.code, target) && plausible_function_start(o, target, true)) o.input.weak_entries.push_back(target);
        }
    };
    // Function pointers stored in one module's data that point into another module (task tables in the
    // executable that name overlay functions, overlay callbacks into the executable).
    auto route_data_pointers = [&](const std::vector<CodeRange> &data, const std::vector<CodeRange> &own_code) {
        for (const auto &range : data) {
            for (std::uint32_t a = (range.start + 3u) & ~3u; a + 4u <= range.end; a += 4u) {
                const std::uint32_t value = memory.load32(a);
                if ((value & 3u) != 0 || in_ranges(own_code, value)) continue;
                if (in_ranges(input.code, value)) {
                    input.weak_entries.push_back(value);
                    continue;
                }
                for (auto &o : overlays) {
                    if (in_ranges(o.input.code, value) && plausible_function_start(o, value)) {
                        o.input.weak_entries.push_back(value);
                    }
                }
            }
        }
    };
    if (!overlays.empty()) {
        route_data_pointers(input.data, input.code);
    }
    for (auto &o : overlays) {
        memory.copy_in(o.load_address, o.bytes);
        route_data_pointers(o.input.data, o.input.code);
    }
    // Round 1, twice: what the first pass finds in one module is called from another, which calls more.
    Analysis analysis;
    const int passes = overlays.empty() ? 1 : 2;
    const std::size_t total = passes * (overlays.size() + 1) + overlays.size();
    std::size_t done = 0;
    const auto next = [&] { return !step || step(++done, total); };
    for (int pass = 0; pass < passes; ++pass) {
        for (auto &o : overlays) {
            memory.copy_in(o.load_address, o.bytes);
            const auto overlay_analysis = analyze(o.input);
            for (const auto t : overlay_analysis.external_calls) route(t, false);
            for (const auto t : overlay_analysis.external_pointers) route_pointer(t);
            if (!next()) return false;
        }
        analysis = analyze(input);
        for (const auto t : analysis.external_calls) route(t, true);
        for (const auto t : analysis.external_pointers) route_pointer(t);
        if (!next()) return false;
    }
    check_patches(input, analysis);

    EmitOptions options;
    options.program_name = name;
    options.entry = programs.executable.entry;
    options.gp = programs.executable.gp;
    options.parts = 0;
    options.code_start = input.code.empty() ? 0u : input.code.front().start;
    options.code_end = input.code.empty() ? 0u : input.code.back().end;
    emit(input, analysis, options);

    for (auto &o : overlays) { // round 2: final analysis and emission
        memory.copy_in(o.load_address, o.bytes);
        const auto overlay_analysis = analyze(o.input);
        check_patches(o.input, overlay_analysis);
        EmitOptions overlay_options;
        overlay_options.program_name = o.identifier;
        overlay_options.gp = programs.executable.gp;
        overlay_options.parts = 0;
        overlay_options.code_start = o.input.code.front().start;
        overlay_options.code_end = o.input.code.front().end;
        overlay_options.overlay_id = o.overlay_id;
        emit(o.input, overlay_analysis, overlay_options);
        if (!next()) return false;
    }
    return true;
}

} // namespace mhf::psp::recomp
