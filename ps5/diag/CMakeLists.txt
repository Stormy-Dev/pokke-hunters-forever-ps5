# The diagnosis title: MHForever's own tests and the PS5's basics (files, threads, memory, floating point) on the console.
# SPDX-License-Identifier: GPL-3.0-or-later
set(src ${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever)
# Off unless asked for: the checks that talk to servers of others (name lookups, the public ad hoc server).
option(MHF_DIAG_ONLINE "The diag title also checks the internet and a public ad hoc server" OFF)
set(online_tests "")
if(MHF_DIAG_ONLINE)
    set(online_tests test_dns_lookup test_adhocctl_server)
endif()
mhf_diag_test(test_fiber EXCLUDE /runtime/src/fiber.cpp)
foreach(t test_hle_io test_iso9660 test_save_crypto test_hle_savedata test_audio_mix test_recomp_analysis
          test_region_data test_frame_matching test_frame_pacing_capture test_shadow_geometry test_texture_filter
          test_texture_pack test_link_protocol test_adhocctl test_adhoc_damaged ${online_tests} test_mhfu_data_bin test_mhfu_sharpness test_mhfu_gathering)
    mhf_diag_test(${t})
endforeach()
mhf_diag_test(test_menu PATHS MHF_FONT_DIR ${src}/third_party/fonts/liberation-sans MHF_JAPANESE_FONT ${MHF_NOTO_SANS_JP})
mhf_diag_test(test_mhfu_region_maps PATHS MHF_MHFU_REGIONS_DIR ${src}/games/mhfu/regions)

# What the tests print (which check failed) into the log.
foreach(t IN LISTS MHF_DIAG_TESTS)
    target_compile_options(diag_${t} PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/printf_to_stderr.h)
endforeach()

set(inc "${CMAKE_CURRENT_BINARY_DIR}/diag_tests.inc")
set(text "")
foreach(t IN LISTS MHF_DIAG_TESTS)
    string(APPEND text "MHF_DIAG_TEST(${t})\n")
endforeach()
file(WRITE "${inc}" "${text}")
# What tools/build-title.sh copies into the title's testdata/ folder, one path per line.
string(REPLACE ";" "\n" data "${MHF_DIAG_DATA}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/testdata.txt" "${data}\n")

add_executable(mhf_diag diag.cpp)
target_include_directories(mhf_diag PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${src}/tests/support ${src}/platforms/psp/runtime/src)
target_compile_definitions(mhf_diag PRIVATE MHF_BUILD_ID="${MHF_BUILD_ID}" MHF_LOG_HOST="${MHF_LOG_HOST}")
if(MHF_DIAG_ONLINE)
    target_compile_definitions(mhf_diag PRIVATE MHF_DIAG_ONLINE)
endif()
foreach(t IN LISTS MHF_DIAG_TESTS)
    target_link_libraries(mhf_diag PRIVATE diag_${t})
endforeach()
target_link_libraries(mhf_diag PRIVATE mhf_psp_runtime)
mhf_ps5_title(mhf_diag)
