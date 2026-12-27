// The DNS question and the reading of its answer (dns_lookup.hpp), without a network: what the PS5's online play
// resolves server names with when the system cannot.

#include "dns_lookup.hpp"

#include "check.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace mhf::psp::adhoc;

void question() {
    const std::vector<std::uint8_t> q = dns::a_query("socom.cc", 0x1234);
    const std::vector<std::uint8_t> want{0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0,
                                         5, 's', 'o', 'c', 'o', 'm', 2, 'c', 'c', 0, 0, 1, 0, 1};
    MHF_CHECK(q == want);
    MHF_CHECK(dns::a_query("socom.cc.", 1).size() == want.size()); // a trailing dot is the same name
    MHF_CHECK(dns::a_query("", 1).empty());
    MHF_CHECK(dns::a_query("a..b", 1).empty());
    MHF_CHECK(dns::a_query("bad name", 1).empty());
    MHF_CHECK(dns::a_query(std::string(64, 'a') + ".cc", 1).empty());
}

// The reply to `q`: a CNAME (its data a pointer to the question's name), then an A record 51.91.124.42.
std::vector<std::uint8_t> reply(const std::vector<std::uint8_t> &q, bool with_a) {
    std::vector<std::uint8_t> r = q;
    r[2] = 0x81;
    r[3] = 0x80;
    r[7] = with_a ? 2 : 1;
    r.insert(r.end(), {0xC0, 0x0C, 0, 5, 0, 1, 0, 0, 0, 60, 0, 2, 0xC0, 0x0C}); // CNAME, its data a pointer to the name
    if (with_a) r.insert(r.end(), {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 51, 91, 124, 42});
    return r;
}

void answer() {
    const std::vector<std::uint8_t> q = dns::a_query("socom.cc", 0xBEEF);
    const std::vector<std::uint8_t> r = reply(q, true);
    const auto a = dns::a_answer(r.data(), r.size(), 0xBEEF);
    MHF_CHECK(a.has_value());
    if (a) {
        const auto *b = reinterpret_cast<const std::uint8_t *>(&*a);
        MHF_CHECK(b[0] == 51 && b[1] == 91 && b[2] == 124 && b[3] == 42);
    }
    MHF_CHECK(!dns::a_answer(r.data(), r.size(), 0xBEEE));     // another question's
    MHF_CHECK(!dns::a_answer(r.data(), r.size() - 1, 0xBEEF)); // cut short
    const std::vector<std::uint8_t> none = reply(q, false);
    MHF_CHECK(!dns::a_answer(none.data(), none.size(), 0xBEEF)); // only the CNAME
    std::vector<std::uint8_t> failed = r;
    failed[3] = 0x83; // NXDOMAIN
    MHF_CHECK(!dns::a_answer(failed.data(), failed.size(), 0xBEEF));
    MHF_CHECK(!dns::a_answer(q.data(), q.size(), 0xBEEF)); // the question itself is no answer
}

} // namespace

int main() {
    question();
    answer();
    return mhf::test::finish("dns_lookup");
}
