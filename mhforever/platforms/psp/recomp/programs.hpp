#pragma once

// From a game's files to analyzed programs, ready for an emitter: the executable and its overlays (docs/04-recompiler.md §4).
// Shared by mhf_recomp and by what translates in the program itself.

#include "analysis.hpp"
#include "emitter.hpp"

#include "psprecomp/elf32.hpp"
#include "psprecomp/guest_memory.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace mhf::psp::recomp {

struct OverlayModule {
    std::string file_name;
    std::string identifier;
    std::uint32_t load_address{};
    std::int32_t overlay_id{};
    std::vector<std::uint8_t> bytes;
    ProgramInput input;
};

// An overlay from the bytes of its file: a 64-byte "MWo3" header, then .text and .data, loaded verbatim at load_address.
OverlayModule make_overlay(const std::string &prefix, const std::string &file_name, std::uint32_t load_address, std::uint32_t text_size,
                           std::uint32_t data_size, std::vector<std::uint8_t> bytes);
// Reads the manifest written by mhfu_extract_overlays and the overlay files next to it.
std::vector<OverlayModule> load_overlays(const std::filesystem::path &manifest, const std::string &prefix);

// The executable's code, data, imports and entry; `memory` gets its image and must outlive the input. Throws when it is no
// program the recompiler takes.
struct Executable {
    ProgramInput input;
    std::uint32_t entry{}, gp{};
};
Executable load_executable(const psprecomp::Elf32Image &elf, psprecomp::GuestMemory &memory);

// Host hooks by canonical name: the functions the region map `symbols` gives them.
// Throws when it lacks one.
std::map<std::uint32_t, std::string> hook_entries(const toml::Document &symbols, const std::vector<std::string> &names);

struct Programs {
    psprecomp::GuestMemory &memory; // the one of `executable`
    std::string name;               // of the executable's program
    Executable executable;
    std::vector<OverlayModule> overlays;
    std::vector<RegionPatch> patches; // of the region map (region_patches, region_guards)
    std::vector<RegionGuard> guards;
};
// Analyzes them together, so that calls between them seed each other, and gives each to `emit`: the executable first, then the
// overlays in order, each with its bytes in memory. `parts` of the options is left at 0 for `emit` to choose. `step`, when
// given, is told how many of how many analyses are done and stops everything by returning false (the result is false then).
using Emit = std::function<void(const ProgramInput &, const Analysis &, EmitOptions)>;
bool emit_programs(Programs &programs, const Emit &emit, const std::function<bool(std::size_t done, std::size_t total)> &step = {});

} // namespace mhf::psp::recomp
