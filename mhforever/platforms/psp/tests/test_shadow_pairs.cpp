// The hunter's pieces from one flip to the next (frontend/shadow_pairs.hpp).
#include "check.hpp"
#include "shadow_pairs.hpp"

int main() {
    using mhf::psp::shadow::pair_in_order;
    using V = std::vector<std::uint64_t>;
    using P = std::vector<std::int32_t>;
    MHF_CHECK((pair_in_order(V{7, 7, 9, 7}, V{7, 7, 9, 7}) == P{0, 1, 2, 3})); // alike, but each its own
    MHF_CHECK((pair_in_order(V{1, 2, 3, 4}, V{1, 2, 4}) == P{0, 1, -1, 2}));   // one came
    MHF_CHECK((pair_in_order(V{1, 2, 4}, V{1, 2, 3, 4}) == P{0, 1, 3}));       // one went
    MHF_CHECK((pair_in_order(V{7, 7, 7}, V{7, 7}) == P{0, 1, -1}));            // no piece stands for two
    MHF_CHECK(pair_in_order(V{}, V{1}).empty());
    MHF_CHECK((pair_in_order(V{1}, V{}) == P{-1}));
    return mhf::test::finish("the hunter's pieces from flip to flip");
}
