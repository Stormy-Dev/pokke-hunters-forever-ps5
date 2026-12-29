// A game's SHA-1 function done by the host: the digest, unaligned too, and the game's own code where memory ends.

#include "mhf/psp/abi.hpp"
#include "mhf/psp/host_sha1.hpp"
#include "mhf/psp/runtime.hpp"

#include "check.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

namespace {

constexpr std::uint32_t kData = 0x08900001u, kDigest = 0x08A00003u;

struct Answer {
    bool skipped;
    std::string digest;
};
Answer digest(mhf::psp::Runtime &rt, std::uint32_t data, std::uint32_t size) {
    mhf::psp::Context ctx{};
    ctx.gpr[2] = 1;
    ctx.gpr[4] = data;
    ctx.gpr[5] = size;
    ctx.gpr[6] = kDigest;
    const bool skipped = mhf::psp::abi::hook_skips(rt, ctx, &mhf::psp::host_sha1);
    MHF_CHECK(ctx.gpr[2] == (skipped ? 0u : 1u));
    std::array<std::uint8_t, 20> bytes{};
    rt.memory().copy_out(kDigest, bytes);
    std::string text;
    for (const std::uint8_t b : bytes) {
        std::array<char, 3> hex{};
        std::snprintf(hex.data(), hex.size(), "%02x", b);
        text += hex.data();
    }
    return {skipped, text};
}

} // namespace

int main() {
    mhf::psp::Runtime rt(mhf::psp::RuntimeOptions{});
    const auto of = [&](std::string_view text) {
        rt.memory().copy_in(kData, std::span(reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
        return digest(rt, kData, static_cast<std::uint32_t>(text.size()));
    };
    // FIPS 180's examples, and nothing at all.
    MHF_CHECK(of("abc").digest == "a9993e364706816aba3e25717850c26c9cd0d89d");
    MHF_CHECK(of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq").digest == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    MHF_CHECK(of("").digest == "da39a3ee5e6b4b0d3255bfef95601890afd80709" && of("").skipped);
    MHF_CHECK(of(std::string(1000000, 'a')).digest == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    // Not all of it is memory: the game's own function is to run.
    MHF_CHECK(!digest(rt, 0x02000000u, 64).skipped);
    return mhf::test::finish("psp_host_sha1");
}
