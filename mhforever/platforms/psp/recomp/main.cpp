// mhf_recomp — function-level Allegrex → C++ recompiler (docs/04-recompiler.md).
//
// Input: a decrypted PSP ELF (our own homebrew, or the developer's own game executable). Output: C++ sources in a
// git-ignored folder. Generated code from a game must never be committed (see CONTRIBUTING.md).

#include "analysis.hpp"
#include "code_version.hpp" // MHF_CODE_VERSION, made by module/checksum.cmake
#include "emitter.hpp"
#include "programs.hpp"

#include "psprecomp/common.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/guest_memory.hpp"
#include "psprecomp/nid_registry.hpp"
#include "psprecomp/sha256.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace mhf::psp::recomp;

namespace {

void usage() {
    std::fprintf(stderr,
                 "usage: mhf_recomp --elf <file.elf> --out <dir> --name <identifier> [--parts N] [--nids nids.csv]\n"
                 "                  [--overlays overlays.toml] [--symbols symbols.toml --hook <name>...]\n"
                 "                  [--list-imports]\n");
}

struct Stats {
    std::size_t functions{}, instructions{}, covered{}, code_words{}, unresolved{};
    void add(const ProgramInput &input, const Analysis &analysis, const EmitResult &r) {
        functions += r.functions;
        instructions += r.instructions;
        unresolved += analysis.unresolved_jumps;
        std::set<std::uint32_t> c;
        for (const auto &[entry, f] : analysis.functions) c.insert(f.instructions.begin(), f.instructions.end());
        covered += c.size();
        for (const auto &range : input.code) code_words += (range.end - range.start) / 4u;
    }
};

void report(const std::string &name, const ProgramInput &input, const Analysis &analysis, const EmitResult &result) {
    Stats s;
    s.add(input, analysis, result);
    std::printf("%s: %zu functions, %zu instructions, %zu imports, %zu jump tables, %zu unresolved jumps, "
                "%zu data-pointer seeds, %zu constant-pointer seeds, coverage %.1f%%\n",
                name.c_str(), result.functions, result.instructions, input.imports.size(), analysis.jump_tables,
                analysis.unresolved_jumps, analysis.data_pointer_seeds, analysis.constant_pointer_seeds,
                s.code_words != 0 ? 100.0 * static_cast<double>(s.covered) / static_cast<double>(s.code_words) : 0.0);
}

} // namespace

int main(int argc, char **argv) {
    fs::path elf_path, out_dir, nids_path, overlays_path, symbols_path;
    std::vector<std::string> hook_names;
    std::string name;
    std::size_t parts = 8;
    bool list_imports = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                usage();
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--elf") elf_path = value();
        else if (arg == "--out") out_dir = value();
        else if (arg == "--name") name = value();
        else if (arg == "--parts") parts = std::stoul(value());
        else if (arg == "--nids") nids_path = value();
        else if (arg == "--list-imports") list_imports = true;
        else if (arg == "--overlays") overlays_path = value();
        else if (arg == "--symbols") symbols_path = value();
        else if (arg == "--hook") hook_names.push_back(value());
        else {
            usage();
            return 2;
        }
    }
    if (elf_path.empty() || (!list_imports && (out_dir.empty() || name.empty()))) {
        usage();
        return 2;
    }

    try {
        const auto elf = psprecomp::Elf32Image::from_file(elf_path);
        const std::string executable = list_imports ? "" : psprecomp::sha256_file(elf_path);
        // 64 MB: a PSP remaster's executable and overlays reach past the PSP's 32 MB (Portable 3rd HD Ver.).
        psprecomp::GuestMemory memory(64u * 1024u * 1024u);
        Programs programs{memory, name, load_executable(elf, memory), {}, {}, {}};
        ProgramInput &input = programs.executable.input;

        if (list_imports) {
            psprecomp::NidRegistry nids;
            if (!nids_path.empty()) {
                nids.load_csv(nids_path);
            }
            for (const auto &imp : input.imports) {
                const auto resolved = nids.resolve(imp.library, imp.nid);
                std::printf("%s %s %s\n", imp.library.c_str(), psprecomp::hex32(imp.nid).c_str(),
                            resolved ? resolved->c_str() : "?");
            }
            return 0;
        }

        // Hooks by canonical name (games/<id>/regions/<id>/symbols.toml).
        if (!hook_names.empty()) {
            if (symbols_path.empty()) {
                std::fprintf(stderr, "error: --hook needs --symbols\n");
                return 2;
            }
            input.hooks = hook_entries(toml::parse_file(symbols_path), hook_names);
        }
        // Data entries by canonical name, read now so that a broken region map fails before the long emission.
        const RegionData region_data = symbols_path.empty() ? RegionData{} : region_data_entries(symbols_path);

        if (!symbols_path.empty()) {
            programs.patches = region_patches(symbols_path);
            programs.guards = region_guards(symbols_path);
        }

        if (!overlays_path.empty()) programs.overlays = load_overlays(overlays_path, name);

        std::set<fs::path> produced{out_dir / (name + "_programs.cpp")};
        std::vector<std::string> names;
        Stats totals;
        emit_programs(programs, [&](const ProgramInput &program, const Analysis &analysis, EmitOptions options) {
            const bool overlay = options.overlay_id >= 0;
            if (overlay) {
                std::size_t instructions = 0;
                for (const auto &[entry, f] : analysis.functions) instructions += f.instructions.size();
                options.parts = std::max<std::size_t>(1, instructions / 8000);
            } else {
                options.parts = parts;
            }
            const auto result = emit_program(program, analysis, options, out_dir);
            produced.insert(result.files.begin(), result.files.end());
            if (overlay) totals.add(program, analysis, result);
            if (!overlay || std::getenv("MHF_RECOMP_VERBOSE") != nullptr) report(options.program_name, program, analysis, result);
            names.push_back(options.program_name);
        });
        const auto &overlays = programs.overlays;
        if (!overlays.empty()) {
            emit_registry(name, names, out_dir);
            std::printf("overlays: %zu modules, %zu functions, %zu instructions, coverage %.1f%%, %zu unresolved jumps\n",
                        overlays.size(), totals.functions, totals.instructions,
                        totals.code_words != 0 ? 100.0 * static_cast<double>(totals.covered) /
                                                     static_cast<double>(totals.code_words)
                                               : 0.0,
                        totals.unresolved);
        } else {
            emit_registry(name, names, out_dir);
        }
        if (!symbols_path.empty()) {
            produced.insert(emit_region_data(name, region_data, out_dir));
        }
        // Remove sources left over from earlier runs (a module that now has fewer parts, a renamed overlay), which
        // would otherwise be picked up by the build.
        for (const auto &entry : fs::directory_iterator(out_dir)) {
            const auto ext = entry.path().extension();
            const auto stem = entry.path().filename().string();
            if ((ext == ".cpp" || ext == ".hpp") && stem.rfind(name, 0) == 0 && !produced.contains(entry.path())) {
                fs::remove(entry.path());
            }
        }
        // Last: code that was only half written does not pass for this version's.
        if (!symbols_path.empty()) emit_code_version(name, MHF_CODE_VERSION, symbols_path, executable, out_dir);
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
}
