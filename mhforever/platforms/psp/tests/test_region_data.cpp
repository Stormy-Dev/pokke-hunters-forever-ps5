// Region data (recomp/emitter.*): the entries of the active region map with the names only other region maps list,
// the header written from them (address or std::nullopt), the file left as it is when nothing changed, and a name that
// is not a C++ identifier refused; the [patches] entries read or refused, and which instructions each patch kind fits.
// Everything is written in a temporary folder from synthetic maps.

#include "emitter.hpp"

#include "check.hpp"

#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>

namespace {

namespace fs = std::filesystem;
using mhf::psp::recomp::RegionData;
using mhf::psp::recomp::emit_region_data;
using mhf::psp::recomp::region_data_entries;

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() / ("mhf_region_data_test_" + std::to_string(std::random_device{}()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write(const fs::path &file, const std::string &text) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << text;
}

std::string read(const fs::path &file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool contains(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

} // namespace

int main() {
    TempDir dir;

    // The active region maps one entry; another region maps it too and one more; a third folder has no map.
    const auto active = dir.path / "regions" / "active_region" / "symbols.toml";
    write(active, "[functions]\nentry_point = 0x08804000\n\n[data]\nmapped_entry = 0x08800100 # u32\n");
    write(dir.path / "regions" / "other_region" / "symbols.toml",
          "[data]\nmapped_entry = 0x08800200\nunmapped_entry = 0x08800300\n");
    fs::create_directories(dir.path / "regions" / "region_without_map");
    const RegionData entries = region_data_entries(active);
    MHF_CHECK(entries.size() == 2);
    MHF_CHECK(entries.at("mapped_entry") == 0x08800100u);
    MHF_CHECK(!entries.at("unmapped_entry").has_value());
    MHF_CHECK(!entries.contains("entry_point")); // [functions] are not data

    const auto out = dir.path / "generated";
    fs::create_directories(out);
    const auto path = emit_region_data("test_program", entries, out);
    MHF_CHECK(path == out / "test_program_region_data.hpp");
    const auto text = read(path);
    MHF_CHECK(contains(text, "#pragma once"));
    MHF_CHECK(contains(text, "namespace mhf::psp::generated::test_program_region_data {"));
    MHF_CHECK(contains(text, "inline constexpr std::optional<std::uint32_t> mapped_entry = 0x08800100u;"));
    MHF_CHECK(contains(text, "inline constexpr std::optional<std::uint32_t> unmapped_entry = std::nullopt;"));

    // Same entries: the file is left as it is, so builds that include it are not redone.
    const auto written = fs::last_write_time(path);
    emit_region_data("test_program", entries, out);
    MHF_CHECK(fs::last_write_time(path) == written);

    // What the code was made with, beside it (a game module is checked against it).
    mhf::psp::recomp::emit_code_version("test_program", "0123", path, "4567", out);
    MHF_CHECK(read(out / "test_program_code_version.txt") == "0123\n");
    MHF_CHECK(read(out / "test_program_executable.txt") == "4567\n");
    MHF_CHECK(read(out / "test_program_symbols.toml") == text);

    bool refused = false;
    try {
        emit_region_data("test_program", {{"2nd-entry", 0x08800100u}}, out);
    } catch (const std::invalid_argument &) {
        refused = true;
    }
    MHF_CHECK(refused);

    // Several releases in one program: every disc's value in the order given, and which discs they are.
    using mhf::psp::recomp::DiscRegionData;
    using mhf::psp::recomp::emit_region_choice;
    const RegionData other_entries = region_data_entries(dir.path / "regions" / "other_region" / "symbols.toml");
    const auto choice_out = dir.path / "choice";
    fs::create_directories(choice_out);
    const auto choice = read(emit_region_choice("test_program", {{"DISC-1", entries}, {"DISC2", other_entries}}, choice_out));
    MHF_CHECK(contains(choice, "#define MHF_REGION_DISCS 2\n"));
    MHF_CHECK(contains(choice, "namespace mhf::psp::generated::test_program_region_data {"));
    MHF_CHECK(contains(choice, "std::array<std::string_view, 2> kDiscs{\"DISC-1\", \"DISC2\"};"));
    MHF_CHECK(contains(choice, "inline constexpr Entry mapped_entry{{0x08800100u, 0x08800200u}};"));
    MHF_CHECK(contains(choice, "inline constexpr Entry unmapped_entry{{std::nullopt, 0x08800300u}};"));
    // Refused: one disc alone, one twice, a name that breaks out of the string, entries that differ, a bad entry name.
    const std::vector<std::vector<DiscRegionData>> bad_choices = {
        {{"DISC1", entries}},
        {{"DISC1", entries}, {"DISC1", other_entries}},
        {{"DISC1", entries}, {"DISC\"2", other_entries}},
        {{"DISC1", entries}, {"DISC2", RegionData{{"mapped_entry", 0x08800100u}}}},
        {{"DISC1", RegionData{{"2nd-entry", 0x08800100u}}}, {"DISC2", RegionData{{"2nd-entry", 0x08800100u}}}},
    };
    for (const auto &bad : bad_choices) {
        bool rejected = false;
        try {
            emit_region_choice("test_program", bad, choice_out);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        MHF_CHECK(rejected);
    }

    // Instruction patches ([patches]): every kind read, with its module and address; an entry that cannot be read is
    // refused; each kind only fits the instructions it can change.
    using mhf::psp::recomp::InstructionPatch;
    using mhf::psp::recomp::patch_mismatch;
    using mhf::psp::recomp::region_patches;
    const auto patched = dir.path / "regions" / "patched_region" / "symbols.toml";
    write(patched, "[patches]\nclear_flag_test = \"lobby_task.ovl 0x09AA2F3C immediate 0\"\n"
                   "skip_branch = \"executable 0x08804010 never\" # comment\n"
                   "host_step = \"executable 0x08804020 call\"\n"
                   "host_gate = \"executable 0x08804000 skip\"\n");
    const auto patches = region_patches(patched);
    MHF_CHECK(patches.size() == 4);
    for (const auto &p : patches) {
        if (p.patch.name == "clear_flag_test") {
            MHF_CHECK(p.module == "lobby_task.ovl" && p.address == 0x09AA2F3Cu);
            MHF_CHECK(p.patch.kind == InstructionPatch::Kind::Immediate && p.patch.immediate == 0);
        } else if (p.patch.name == "skip_branch") {
            MHF_CHECK(p.module == "executable" && p.address == 0x08804010u);
            MHF_CHECK(p.patch.kind == InstructionPatch::Kind::Never);
        } else if (p.patch.name == "host_gate") {
            MHF_CHECK(p.module == "executable" && p.address == 0x08804000u);
            MHF_CHECK(p.patch.kind == InstructionPatch::Kind::Skip);
        } else {
            MHF_CHECK(p.patch.name == "host_step" && p.module == "executable" && p.address == 0x08804020u);
            MHF_CHECK(p.patch.kind == InstructionPatch::Kind::Call);
        }
    }
    for (const char *bad : {"\"lobby_task.ovl 0x09AA2F3C immediate\"", "\"lobby_task.ovl 0x09AA2F3C sometimes\"",
                            "\"lobby_task.ovl 0x09AA2F3C immediate 0x10000\"", "\"0x09AA2F3C never\"",
                            "\"executable 0x08804020 call 1\"", "\"executable 0x08804000 skip 1\""}) {
        write(patched, std::string("[patches]\nbad = ") + bad + "\n");
        bool rejected = false;
        try {
            (void)region_patches(patched);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        MHF_CHECK(rejected);
    }
    // Guarded words ([guards]): a module and one or more addresses; an entry without either is refused.
    using mhf::psp::recomp::region_guards;
    const auto guarded = dir.path / "regions" / "guarded_region" / "symbols.toml";
    write(guarded, "[guards]\noption_hooks = \"option_task.ovl 0x09A5AE14 0x09A5AE18\" # comment\n"
                   "boot = \"executable 0x08804010\"\n");
    const auto guards = region_guards(guarded);
    MHF_CHECK(guards.size() == 2);
    for (const auto &g : guards) {
        if (g.module == "option_task.ovl") {
            MHF_CHECK(g.addresses == (std::vector<std::uint32_t>{0x09A5AE14u, 0x09A5AE18u}));
        } else {
            MHF_CHECK(g.module == "executable" && g.addresses == std::vector<std::uint32_t>{0x08804010u});
        }
    }
    for (const char *bad : {"\"option_task.ovl\"", "\"0x09A5AE14\"", "\"option_task.ovl 0x09A5AE14 later\""}) {
        write(guarded, std::string("[guards]\nbad = ") + bad + "\n");
        bool rejected = false;
        try {
            (void)region_guards(guarded);
        } catch (const std::invalid_argument &) {
            rejected = true;
        }
        MHF_CHECK(rejected);
    }

    InstructionPatch immediate;
    immediate.kind = InstructionPatch::Kind::Immediate;
    InstructionPatch never;
    never.kind = InstructionPatch::Kind::Never;
    const auto andi = psprecomp::decode_allegrex(0x30420020u);  // andi v0, v0, 0x20
    const auto bne = psprecomp::decode_allegrex(0x1440015Fu);   // bne v0, zero, +0x15F
    const auto b = psprecomp::decode_allegrex(0x10000004u);     // beq zero, zero (always taken)
    const auto lw = psprecomp::decode_allegrex(0x8E62004Cu);    // lw v0, 0x4C(s3)
    const auto lui = psprecomp::decode_allegrex(0x3C024000u);   // lui v0, 0x4000 (a float's upper half)
    MHF_CHECK(patch_mismatch(andi, immediate).empty());
    MHF_CHECK(patch_mismatch(lui, immediate).empty());
    MHF_CHECK(!patch_mismatch(lw, immediate).empty());
    MHF_CHECK(!patch_mismatch(bne, immediate).empty());
    MHF_CHECK(patch_mismatch(bne, never).empty());
    MHF_CHECK(!patch_mismatch(b, never).empty());
    MHF_CHECK(!patch_mismatch(andi, never).empty());
    InstructionPatch call;
    call.kind = InstructionPatch::Kind::Call;
    MHF_CHECK(patch_mismatch(andi, call).empty() && patch_mismatch(lw, call).empty() && patch_mismatch(bne, call).empty());
    InstructionPatch skip; // any instruction: the recompiler checks that it is a function's entry
    skip.kind = InstructionPatch::Kind::Skip;
    MHF_CHECK(patch_mismatch(andi, skip).empty() && patch_mismatch(lw, skip).empty());

    return mhf::test::finish("region_data");
}
