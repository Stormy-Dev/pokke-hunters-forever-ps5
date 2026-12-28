#include "releases.hpp"

namespace mhf::psp::setup {

const std::vector<Release> &releases() {
    static const std::vector<Release> list = {
#include "setup_releases.inc"
    };
    return list;
}

const Release *release_of(std::string_view disc_id) {
    for (const Release &r : releases()) {
        if (r.disc_id == disc_id) return &r;
    }
    return nullptr;
}

} // namespace mhf::psp::setup
