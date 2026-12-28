#pragma once

// The discs a console can set up by itself, from games/mhfu/regions/*/region.toml (identification data only).

#include "install/executable_preparation.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace mhf::psp::setup {

struct Release {
    std::string disc_id;  // "ULUS10391"
    std::string version;  // "1.01"
    std::string market;   // "US"
    launcher::install::ExecutableIdentity executable;
    std::string overlay_files; // the files of DATA.BIN with overlays: "63-76 5542-5808"
    std::string overlays_sha1; // of their code
};

[[nodiscard]] const std::vector<Release> &releases();
[[nodiscard]] const Release *release_of(std::string_view disc_id);

} // namespace mhf::psp::setup
