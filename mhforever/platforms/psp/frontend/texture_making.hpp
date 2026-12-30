#pragma once

// Textures that the program around the game can make while the game runs or before its next start (the PS5's sharpened ones): the menu
// offers it, and they are the first of its two texture packs (LiveSettings::texture_pack_folder), there once they are done.
// One for all players of a split screen. The menu and the renderers read it, the program's own thread writes to it.

#include <atomic>
#include <cstdint>
#include <functional>

namespace mhf::psp::textures {

struct Making {
    enum class State { not_made, running, next_start, failed, done };
    std::atomic<State> state{State::not_made};
    std::atomic<bool> use_when_done{true}; // false: from then on they are only there to choose
    std::atomic<int> percent{0};
    std::atomic<int> minutes_left{0}; // 0: not known yet
    std::atomic<std::uint32_t> pictures_late{0}; // since the game began, counted by the compositor: whether there is room for the work
    int minutes_behind{}, minutes_before{}; // what making them takes, about: while playing, and before the game starts
    // From the menu, on any player's thread; each returns at once.
    std::function<void()> start, at_next_start, stop;
};

// nullptr: nothing to make. Set before the game starts; it outlives the game.
inline Making *&making() {
    static Making *the_one = nullptr;
    return the_one;
}

} // namespace mhf::psp::textures
