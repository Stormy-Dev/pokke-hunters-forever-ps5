#pragma once

// Freedom Unite's pictures behind its menus and loading screens that hold no text of their own (backdrops.hpp): in a view
// wider than the PSP's screen they fill it. Hashes of the game's textures, as MHF_HUD_LOG=1 lists them ("[backdrop]"); the
// American and the European release have the same ones, in every language (compared in both, 2026-12-28).
// Left at the PSP's shape: the title and the language choice, whose picture holds the title or the hunters it is about.

#include "backdrops.hpp"

#include <cstdint>
#include <utility>

namespace mhf::mhfu {

inline constexpr std::pair<std::uint64_t, psp::Backdrop> kWideBackdrops[] = {
    {0xAFBDED3606A3EFFBull, psp::Backdrop::map},     // "Now Loading"
    {0xCA7C2AAD69EAF068ull, psp::Backdrop::picture}, // the jungle behind the game menu and the choice of the hunter
    // The paper behind the messages at the start: a piece of the sheet with the game's icons, which has words on it too.
    {0xA5D2DB00ADFA1141ull, psp::Backdrop::picture}, // English
    {0xA95128882D3E9C98ull, psp::Backdrop::picture}, // French
    {0x91C844651657CC16ull, psp::Backdrop::picture}, // German
    {0x4BB37FF2DA9C835Bull, psp::Backdrop::picture}, // Italian
    {0x098E3504E3EDC7BAull, psp::Backdrop::picture}, // Spanish
};

} // namespace mhf::mhfu
