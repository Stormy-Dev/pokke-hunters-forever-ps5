#pragma once

// Debugging: what the monster of a test run does (monster << 16 | step << 8 | group; 0: nothing), told by the game's host and shown
// and measured by the renderer with MHF_RUN_NOTE.

#include <atomic>
#include <cstdint>

namespace mhf::psp {

inline std::atomic<std::uint32_t> test_action{0};

} // namespace mhf::psp
