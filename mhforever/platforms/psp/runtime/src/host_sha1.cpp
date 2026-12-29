#include "mhf/psp/host_sha1.hpp"

#include "mhf/psp/runtime.hpp"

#include "ext/libkirk/SHA1.h"

#include <array>
#include <cstdint>
#include <vector>

namespace mhf::psp {

void host_sha1(Runtime &rt, Context &ctx) {
    const std::uint32_t data = ctx.gpr[4], size = ctx.gpr[5], digest = ctx.gpr[6];
    auto &memory = rt.memory();
    if ((size != 0 && !memory.contains(data, size)) || !memory.contains(digest, 20u)) return;
    std::vector<std::uint8_t> bytes(size);
    if (size != 0) memory.copy_out(data, bytes);
    SHA_CTX sha;
    SHAInit(&sha);
    SHAUpdate(&sha, bytes.data(), static_cast<int>(size));
    std::array<std::uint8_t, 20> out{};
    SHAFinal(out.data(), &sha);
    memory.copy_in(digest, out);
    ctx.gpr[2] = 0;
    abi::skip_call(rt);
}

} // namespace mhf::psp
