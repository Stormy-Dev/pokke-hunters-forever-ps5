#pragma once

// A test built with the region data of several releases takes the disc to test as its argument (CMakeLists.txt); one built
// for a single release takes none.
#include "mhfu_region_data.hpp"

inline bool choose_disc([[maybe_unused]] int argc, [[maybe_unused]] char **argv) {
#if defined(MHF_REGION_DISCS)
    return argc == 2 && mhf::psp::generated::mhfu_region_data::choose_disc(argv[1]);
#else
    return true;
#endif
}
