# T2: the PS5 host on its own (see probe.cpp).
# SPDX-License-Identifier: GPL-3.0-or-later
add_executable(mhf_hostprobe probe.cpp pads.cpp)
target_compile_definitions(mhf_hostprobe PRIVATE MHF_BUILD_ID="${MHF_BUILD_ID}" MHF_LOG_HOST="${MHF_LOG_HOST}")
target_link_libraries(mhf_hostprobe PRIVATE mhf_ps5_host mhf_ps5_common)
mhf_ps5_title(mhf_hostprobe)
