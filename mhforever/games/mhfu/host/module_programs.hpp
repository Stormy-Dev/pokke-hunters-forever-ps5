#pragma once

#include "game_module.hpp"

#include <filesystem>
#include <string>
#include <string_view>

namespace mhf::mhfu {

// Its file name, "mhfu-<disc>.so". In a program for several releases both need the disc chosen first (choose_disc in
// mhfu_region_data.hpp).
[[nodiscard]] std::string game_module_name();

// Where a program on a PC has it: MHF_GAME_MODULE, or beside the program.
[[nodiscard]] std::filesystem::path game_module_path();

// Loads the release's game module, once, before the first use of mhfu_programs(). `executable`: the executable.elf that is going to
// run; a module made from another one is refused. Any number of threads may call it at once: it is loaded for the first.
[[nodiscard]] psp::module::Result load_game_module(const std::filesystem::path &path, const std::filesystem::path &executable);

// Whether load_game_module would take it, for a program that has yet to choose between its discs: nothing in it runs and nothing of
// it stays.
[[nodiscard]] psp::module::Result check_game_module(std::string_view disc, const std::filesystem::path &path, const std::filesystem::path &executable);

} // namespace mhf::mhfu
