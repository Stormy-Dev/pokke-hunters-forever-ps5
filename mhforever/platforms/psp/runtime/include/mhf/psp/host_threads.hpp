#pragma once

// The host threads a game runs on: the CPU time of the two that set the pace (the game's own, where every PSP thread is a
// fiber, and the drawing one), and which cores a thread may use on a phone (host/cores.hpp).

#include "host/cores.hpp"

#include <cstdint>

namespace mhf::psp {

class Runtime;

// CPU time used so far by the calling thread, in microseconds (0 where the system cannot tell).
std::uint64_t host_thread_cpu_us();
// The thread's of this runtime's game, as of its last frame (each split-screen player has a game thread of their own).
[[nodiscard]] std::uint64_t game_thread_cpu_us(Runtime &rt);

using host::Cores;
using host::use_cores;

} // namespace mhf::psp
