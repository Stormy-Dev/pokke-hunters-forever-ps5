# Does HDR10 reach the display (see probe.cpp)?
# SPDX-License-Identifier: GPL-3.0-or-later
add_executable(mhf_hdrprobe probe.cpp)
target_compile_definitions(mhf_hdrprobe PRIVATE MHF_BUILD_ID="${MHF_BUILD_ID}" MHF_LOG_HOST="${MHF_LOG_HOST}")
target_link_libraries(mhf_hdrprobe PRIVATE mhf_ps5_host mhf_ps5_common)
mhf_ps5_title(mhf_hdrprobe)
