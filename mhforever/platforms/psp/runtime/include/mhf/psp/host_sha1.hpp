// A game's own SHA-1 function done by the host: a Skip patch's hook (region map [patches]).
#pragma once

#include "mhf/psp/abi.hpp"

namespace mhf::psp {

// At the entry of a function (data, size, digest[20]) that returns 0. Out of memory, the game's own code runs.
void host_sha1(Runtime &rt, Context &ctx);

} // namespace mhf::psp
