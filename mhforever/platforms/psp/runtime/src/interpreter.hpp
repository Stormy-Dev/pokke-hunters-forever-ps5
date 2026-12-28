#pragma once

#include "mhf/psp/runtime.hpp"

#include <cstdint>

namespace psprecomp {
struct DecodedInstruction;
class GuestMemory;
} // namespace psprecomp

namespace mhf::psp {

// Runs the guest function at `address` with the interpreter until it returns to its caller ($ra at entry).
void interpret_call(Runtime &rt, Context &ctx, std::uint32_t address);

// Where the interpreter last jumped backwards (0 if never): a stuck game is looping around there.
std::uint32_t interpreter_last_backward_branch(Runtime &rt);

// Executes one instruction that is no branch or jump, for direct code (../../direct): the ones it has no code of its own for.
void interpret_instruction(Runtime &rt, Context &ctx, const psprecomp::DecodedInstruction &d);

// Executes one VFPU (or unclassified Allegrex vector) instruction; false if it is not implemented.
// `rs_value` is the GPR base register value for the unaligned quad loads/stores.
bool interpret_vfpu(Context &ctx, psprecomp::GuestMemory &mem, const psprecomp::DecodedInstruction &d,
                    std::uint32_t rs_value);

} // namespace mhf::psp
