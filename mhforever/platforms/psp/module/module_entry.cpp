// The one source of a game module besides the recompiled code: what the program reads first (module_info.hpp).
// MHF_MODULE_PROGRAMS names the generated function that lists the programs (mhfu_programs), MHF_MODULE_DISC the disc.
#include "module_info.hpp"

#include "mhf/psp/generated.hpp"
#include "module_abi.hpp" // MHF_MODULE_ABI and MHF_MODULE_EXECUTABLE, made by checksum.cmake

#define MHF_TEXT2(x) #x
#define MHF_TEXT(x) MHF_TEXT2(x)

namespace mhf::psp::generated {
std::span<const Program *const> MHF_MODULE_PROGRAMS();
}

namespace {
const mhf::psp::Program *const *programs(std::size_t *count) {
    const auto all = mhf::psp::generated::MHF_MODULE_PROGRAMS();
    *count = all.size();
    return all.data();
}
} // namespace

static_assert(offsetof(mhf::psp::module::Info, system) == 73); // SYSTEM_AT in seal_module.py
extern "C" __attribute__((visibility("default"), used)) const mhf::psp::module::Info mhf_game_module = {
    {'M', 'H', 'F', 'G', 'A', 'M', 'E', '2'}, MHF_MODULE_ABI,
#if defined(__PROSPERO__) || defined(PS5)
    "ps5",
#else
    "linux",
#endif
    MHF_TEXT(MHF_MODULE_DISC), MHF_MODULE_EXECUTABLE, MHF_MODULE_ABI_FORMAT,
    {mhf::psp::module::kSizes[0], mhf::psp::module::kSizes[1], mhf::psp::module::kSizes[2]}, &programs};
