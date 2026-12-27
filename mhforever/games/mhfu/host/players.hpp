#pragma once

// Split screen: several players in one process, each with a runtime of their own (main.cpp, not ready yet). Each
// player needs a save folder, an ad hoc nickname and an ad hoc MAC address of their own; when the command line names
// none for a player, they are made from player 1's. Apart from the game so it can be tested without it.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace mhf::mhfu {

inline constexpr int kMostPlayers = 4;

// The player an option of players 2 to kMostPlayers names: "--memstick-p3" with `option` "--memstick-p" is player
// index 2 (player 3). Nothing for any other argument.
[[nodiscard]] inline std::optional<int> option_player(std::string_view arg, std::string_view option) {
    if (arg.size() != option.size() + 1 || !arg.starts_with(option)) return std::nullopt;
    const int number = arg.back() - '0';
    if (number < 2 || number > kMostPlayers) return std::nullopt;
    return number - 1;
}

// Player `index`'s save folder made from player 1's: "memstick" -> "memstick-p2" (a trailing separator is dropped).
[[nodiscard]] inline std::filesystem::path player_memstick(const std::filesystem::path &first, int index) {
    if (index == 0) return first;
    std::filesystem::path root = first;
    if (!root.has_filename() && root.has_parent_path()) root = root.parent_path(); // "saves/" -> "saves"
    root += "-p" + std::to_string(index + 1);
    return root;
}

// Player `index`'s ad hoc nickname made from player 1's: "Hunter" -> "Hunter 2".
[[nodiscard]] inline std::string player_nickname(const std::string &first, int index) {
    return index == 0 ? first : first + " " + std::to_string(index + 1);
}

// Player `index`'s ad hoc MAC address made from player 1's: the last byte counts on. All zeros stay all zeros: the
// runtime then makes each one from the player's own nickname.
[[nodiscard]] inline std::array<std::uint8_t, 6> player_mac(const std::array<std::uint8_t, 6> &first, int index) {
    std::array<std::uint8_t, 6> mac = first;
    if (mac == std::array<std::uint8_t, 6>{}) return mac;
    mac[5] = static_cast<std::uint8_t>(mac[5] + index);
    return mac;
}

} // namespace mhf::mhfu
