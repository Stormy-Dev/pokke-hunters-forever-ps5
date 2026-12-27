// Each player's save folder, ad hoc nickname and MAC address (games/mhfu/host/players.hpp). No game data.

#include "check.hpp"
#include "players.hpp"

#include <array>
#include <cstdint>
#include <filesystem>

using namespace mhf::mhfu;

int main() {
    // Options of players 2 to 4 only.
    MHF_CHECK(option_player("--memstick-p2", "--memstick-p") == 1);
    MHF_CHECK(option_player("--memstick-p4", "--memstick-p") == 3);
    MHF_CHECK(!option_player("--memstick-p1", "--memstick-p"));
    MHF_CHECK(!option_player("--memstick-p5", "--memstick-p"));
    MHF_CHECK(!option_player("--memstick-p22", "--memstick-p"));
    MHF_CHECK(!option_player("--memstick", "--memstick-p"));
    MHF_CHECK(option_player("--adhoc-nick-p3", "--adhoc-nick-p") == 2);
    MHF_CHECK(!option_player("--adhoc-nick-p3", "--memstick-p"));

    // Save folders: player 1 keeps --memstick's, the others get their own next to it.
    MHF_CHECK(player_memstick("memstick", 0) == std::filesystem::path("memstick"));
    MHF_CHECK(player_memstick("memstick", 1) == std::filesystem::path("memstick-p2"));
    MHF_CHECK(player_memstick("/data/saves/", 3) == std::filesystem::path("/data/saves-p4"));
    MHF_CHECK(player_memstick("a/b", 2) == std::filesystem::path("a/b-p3"));

    // Nicknames: different for every player, so the MACs made from them differ too.
    MHF_CHECK(player_nickname("Hunter", 0) == "Hunter");
    MHF_CHECK(player_nickname("Hunter", 1) == "Hunter 2");

    // MACs: all zeros stay (made from the nickname), a given one counts on in its last byte.
    const std::array<std::uint8_t, 6> none{};
    MHF_CHECK(player_mac(none, 2) == none);
    const std::array<std::uint8_t, 6> given{0x02, 0xAB, 0xCD, 0xEF, 0x01, 0xFF};
    MHF_CHECK(player_mac(given, 0) == given);
    const auto second = player_mac(given, 1);
    MHF_CHECK(second[0] == 0x02 && second[4] == 0x01 && second[5] == 0x00);
    MHF_CHECK(player_mac(given, 2) != player_mac(given, 3));

    return mhf::test::finish("mhfu players");
}
