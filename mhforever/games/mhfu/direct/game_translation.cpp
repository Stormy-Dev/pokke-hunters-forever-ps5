#include "game_translation.hpp"

#include "file.hpp"
#include "poison_write.hpp"
#include "translate.hpp"

#include "mhfu_region_maps.hpp" // kRegionMaps: {disc, version, symbols.toml}; kHooks (CMakeLists.txt)

#include "psprecomp/common.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/guest_memory.hpp"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace mhf::mhfu {
namespace {

namespace recomp = psp::recomp;
namespace direct = psp::direct;

constexpr char kQuestOverlay[] = "game_task.ovl";

const RegionMap *map_of(std::string_view disc) {
    const auto it = std::find_if(std::begin(kRegionMaps), std::end(kRegionMaps), [&](const RegionMap &m) { return m.disc == disc; });
    return it != std::end(kRegionMaps) ? it : nullptr;
}

// The two observations around the poison's HP write, in the map's terms.
std::vector<recomp::RegionPatch> poison_patches(const std::vector<recomp::OverlayModule> &overlays, const std::vector<recomp::RegionPatch> &others) {
    const auto o = std::find_if(overlays.begin(), overlays.end(), [](const auto &m) { return m.file_name == kQuestOverlay; });
    if (o == overlays.end()) return {};
    std::uint32_t text = 0;
    std::memcpy(&text, o->bytes.data() + 12, 4);
    std::vector<std::uint32_t> code(std::min<std::size_t>(text, o->bytes.size() - 64) / 4u);
    std::memcpy(code.data(), o->bytes.data() + 64, code.size() * 4u);
    const auto write = find_poison_write(code);
    if (!write) return {};
    const std::uint32_t pc = o->load_address + 64u + static_cast<std::uint32_t>(write->index) * 4u;
    for (const auto &p : others)
        if (p.module == kQuestOverlay && (p.address == pc || p.address == pc + 4u)) return {};
    std::vector<recomp::RegionPatch> result(2);
    for (std::size_t i = 0; i < 2; ++i) {
        result[i].module = kQuestOverlay;
        result[i].address = pc + static_cast<std::uint32_t>(i) * 4u;
        result[i].patch.name = i == 0 ? "mh_poison_before" : "mh_poison_after";
        result[i].patch.kind = recomp::InstructionPatch::Kind::Call;
    }
    return result;
}

} // namespace

std::string_view direct_version(std::string_view disc) {
    const auto *map = map_of(disc);
    return map != nullptr ? map->version : std::string_view{};
}

Translation translate_game(TranslationInput input, const TranslationOptions &options) {
    const auto *region = map_of(input.disc);
    if (region == nullptr) throw std::runtime_error("there is no region map for " + input.disc);
    std::istringstream text{std::string(region->symbols)};
    const auto map = recomp::toml::parse(text, input.disc);
    const auto patches = recomp::region_patches(map, input.disc);
    const auto poison = poison_patches(input.overlays, patches);

    Translation result;
    if (poison.empty()) result.warnings.emplace_back("no poison numbers: the place in the quest's code was not found");
    const auto elf = psprecomp::Elf32Image::from_bytes(std::move(input.executable), "executable.elf");
    direct::TranslateOptions how;
    how.threads = options.threads;
    how.cancel = options.stop;
    const auto stopped = [&] { return options.stop != nullptr && options.stop->load(std::memory_order_relaxed); };

    // Without the observations when one of them is on no instruction that was found: they are not worth the game.
    for (bool with_poison = !poison.empty();; with_poison = false) {
        psprecomp::GuestMemory memory(64u * 1024u * 1024u);
        recomp::Programs programs{memory, kProgramName, recomp::load_executable(elf, memory), {}, patches, recomp::region_guards(map, input.disc)};
        programs.executable.input.hooks = recomp::hook_entries(map, {std::begin(kHooks), std::end(kHooks)});
        if (with_poison) {
            programs.patches.insert(programs.patches.end(), poison.begin(), poison.end());
            programs.overlays = input.overlays;
        } else {
            programs.overlays = std::move(input.overlays);
        }
        std::vector<direct::Code> code;
        try {
            const bool all = recomp::emit_programs(programs, [&](const recomp::ProgramInput &program, const recomp::Analysis &analysis, const recomp::EmitOptions &o) {
                if (auto c = direct::translate(program, analysis, o, how)) code.push_back(std::move(*c));
            }, [&](std::size_t done, std::size_t total) {
                if (options.progress) options.progress(done, total);
                return !stopped();
            });
            if (!all || stopped()) return result;
        } catch (const std::runtime_error &e) {
            if (!with_poison || std::string_view(e.what()).find("patch mh_poison_") == std::string_view::npos) throw;
            result.warnings.emplace_back(std::string("no poison numbers: ") + e.what());
            continue;
        }
        for (const auto &c : code) {
            result.functions += c.functions.size();
            result.code_bytes += c.code.size();
            for (const auto address : c.interpreted) result.interpreted.push_back(c.name + " " + psprecomp::hex32(address));
        }
        result.file = direct::write_file(code, {region->version, input.disc, input.executable_sha256, input.overlays_sha256});
        if (result.file.empty()) throw std::runtime_error("the game code cannot be written: its names are too long");
        return result;
    }
}

} // namespace mhf::mhfu
