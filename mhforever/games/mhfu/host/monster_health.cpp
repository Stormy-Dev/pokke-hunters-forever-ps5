#include "monster_health.hpp"

#include "data_bin.hpp"
#include "iso9660.hpp"
#include "mhfu_region_data.hpp" // generated from this release's regions/<disc>/symbols.toml [data]
#include "monster_health_logic.hpp"
#include "wiki_extract.hpp"

#include <array>
#include <chrono>
#include <fstream>
#include <stdexcept>
#include <string_view>

namespace mhf::mhfu {
namespace {

namespace region = psp::generated::mhfu_region_data;

// Struct offsets, found in the US release (2026-12-13): the same instructions read them in the European one.
constexpr std::uint32_t kGameSysPlayerId = 0x28;      // u8 in GameSys: the player slot this machine plays
constexpr std::uint32_t kGameSysMenu = 0x10, kCockpitMenu = 0x604, kCockpitWindow = 0x52F; // a game menu is open
constexpr std::uint32_t kPlayerManagerPlayers = 0x0C; // Player*[6] in the PlayerManager, by player slot
constexpr std::uint32_t kPlayerSlots = 6;
// The hunter and the monsters alike: the zone (stage) it is in, its health and the most it can have (s16 each; CWCheat's
// "HP Display" for ULUS10391 reads the health of mh_large_monsters' monsters).
constexpr std::uint32_t kObjectZone = 0x29A, kObjectHealth = 0x2E4, kObjectHealthMost = 0x41E;
constexpr std::uint32_t kMonsterKind = 0x1E8; // u8: the monster id (the wiki's)
constexpr std::uint32_t kLargeMonsterSlots = 3;

constexpr bool kMapped = region::mh_game_sys && region::mh_player_manager && region::mh_horn_songs && region::mh_large_monsters;

} // namespace

bool MonsterHealthReader::mapped() { return kMapped; }

std::optional<overlay::MonsterHealthPanel> MonsterHealthReader::read(psp::Runtime &rt, bool numbers) {
    if constexpr (!kMapped) {
        (void)rt;
        (void)numbers;
        return std::nullopt;
    } else {
        if (!started_) {
            started_ = true;
            if (!load_names_) load_names_ = [] { return std::vector<std::string>{}; };
            loading_ = std::async(std::launch::async, load_names_);
        }
        if (!names_ready_) {
            if (loading_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return std::nullopt;
            names_ = loading_.get();
            names_ready_ = true;
        }
        // In a quest: the quest overlay (game_task.ovl, where the table is) is loaded.
        const psp::Program *overlay = rt.active_overlay_at(*region::mh_horn_songs);
        if (overlay == nullptr || !std::string_view(overlay->name).ends_with("_ovl_game_task")) return std::nullopt;
        const psprecomp::GuestMemory &memory = rt.memory();
        const std::uint32_t game_sys = memory.load32(*region::mh_game_sys);
        if (!memory.contains(game_sys + kGameSysPlayerId, 1)) return std::nullopt;
        if constexpr (region::mh_cockpit.has_value()) { // hidden while one of the game's own menus is open over the HUD
            const std::uint32_t cockpit = memory.load32(*region::mh_cockpit);
            const bool menu = memory.load8(game_sys + kGameSysMenu) != 0 ||
                              (memory.contains(cockpit + kCockpitMenu, 1) &&
                               (memory.load8(cockpit + kCockpitMenu) != 0 || memory.load8(cockpit + kCockpitWindow) != 0));
            if (menu) return std::nullopt;
        }
        const std::uint32_t slot = memory.load8(game_sys + kGameSysPlayerId);
        const std::uint32_t manager = memory.load32(*region::mh_player_manager);
        if (slot >= kPlayerSlots || !memory.contains(manager + kPlayerManagerPlayers, kPlayerSlots * 4)) return std::nullopt;
        const std::uint32_t player = memory.load32(manager + kPlayerManagerPlayers + slot * 4);
        if (!memory.contains(player + kObjectZone, 2)) return std::nullopt;
        const std::uint16_t zone = memory.load16(player + kObjectZone);

        std::array<MonsterSlot, kLargeMonsterSlots> slots{};
        for (std::uint32_t i = 0; i < kLargeMonsterSlots; ++i) {
            const std::uint32_t at = *region::mh_large_monsters + i * 4;
            if (!memory.contains(at, 4)) return std::nullopt;
            const std::uint32_t monster = memory.load32(at);
            if (monster == 0 || !memory.contains(monster, kObjectHealthMost + 2)) continue;
            slots[i] = {monster, memory.load8(monster + kMonsterKind), memory.load16(monster + kObjectHealth),
                        memory.load16(monster + kObjectHealthMost), memory.load16(monster + kObjectZone)};
        }
        overlay::MonsterHealthPanel panel{monster_health_rows(slots, zone, names_), numbers};
        if (panel.monsters.empty()) return std::nullopt;
        return panel;
    }
}

std::vector<std::string> load_monster_names(const std::filesystem::path &iso_path, const std::filesystem::path &executable,
                                            std::uint32_t reference_text, std::uint32_t language_text) {
    try {
        // As the wiki reads the game's text (host/main.cpp, extract_wiki): the player's own prepared executable and ISO.
        std::ifstream file(executable, std::ios::binary | std::ios::ate);
        if (!file || file.tellg() <= 0 || file.tellg() > 64 * 1024 * 1024) return {};
        std::vector<std::uint8_t> exe(static_cast<std::size_t>(file.tellg()));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char *>(exe.data()), static_cast<std::streamsize>(exe.size()))) return {};
        psp::IsoImage iso(iso_path);
        const auto entry = iso.find("/PSP_GAME/USRDIR/DATA.BIN");
        if (!entry) return {};
        const auto data = DataBin::open([&](std::uint64_t offset, std::size_t size) { return iso.read_file(*entry, offset, size); },
                                        entry->size, find_substitution_table_candidates(exe));
        if (!data) return {};
        for (const auto id : {reference_text, language_text}) {
            if (id >= data->files().size() || data->files()[id].size > 8u * 1024 * 1024) return {};
        }
        return wiki::monster_names(data->read(reference_text), data->read(language_text));
    } catch (const std::exception &) {
        return {}; // the rows then show kUnnamedMonster
    }
}

} // namespace mhf::mhfu
