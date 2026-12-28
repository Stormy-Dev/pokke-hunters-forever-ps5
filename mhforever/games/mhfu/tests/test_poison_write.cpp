// Finding the poison's HP write. Made-up instructions only.
#include "check.hpp"
#include "poison_write.hpp"

#include <vector>

using mhf::mhfu::find_poison_write;
using mhf::mhfu::PoisonWrite;

namespace {

std::vector<std::uint32_t> sample(std::uint32_t reg = 19) {
    const auto ref = [&](std::uint32_t op, std::uint32_t offset) { return op << 26u | reg << 21u | 2u << 16u | offset; };
    return {ref(37, 0x454), ref(33, 0x452), ref(41, 0x452), ref(33, 0x2E4), 35, ref(41, 0x2E4), 0};
}

} // namespace

int main() {
    for (const unsigned reg : {2u, 18u, 25u, 30u}) MHF_CHECK(find_poison_write(sample(reg)) == (PoisonWrite{5, reg}));
    MHF_CHECK(!find_poison_write({}));
    MHF_CHECK(!find_poison_write(sample(0)));
    MHF_CHECK(!find_poison_write(sample(29)));
    auto code = sample();
    code.pop_back(); // nothing after it for the second observation
    MHF_CHECK(!find_poison_write(code));
    code = sample();
    const auto again = sample();
    code.insert(code.end(), again.begin(), again.end()); // two of them
    MHF_CHECK(!find_poison_write(code));
    for (std::size_t i = 0; i < 5; ++i) { // each part of what it is told by
        code = sample();
        code[i] = 0;
        MHF_CHECK(!find_poison_write(code));
    }
    code = sample();
    code[1] = 0;
    code.insert(code.begin() + 5, sample(18)[1]); // the timer of another monster
    MHF_CHECK(!find_poison_write(code));
    for (const std::uint32_t word : {4u << 26u, 8u | 31u << 21u}) { // the store in a delay slot
        code = sample();
        code.insert(code.begin() + 5, word);
        MHF_CHECK(!find_poison_write(code));
    }
    return mhf::test::finish("mhfu_poison_write");
}
