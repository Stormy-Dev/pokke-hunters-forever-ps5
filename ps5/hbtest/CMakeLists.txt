# T3: MHForever's own PSP test programs (mhforever/homebrew) on the PS5, and the same runner on the PC as a check.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# A cross build cannot run mhf_recomp, so the recompiled sources come from the PC build (toolchain/b.sh pc, with pspdev
# in the image): <PC build>/homebrew/generated/hb_<name>/ and the programs' ELFs in <PC build>/homebrew/<name>_psp/.
# The programs and what each must print are read from mhforever/homebrew/CMakeLists.txt, as ctest checks them.
set(MHF_PS5_HOMEBREW_BUILD "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/build/linux-clang/homebrew" CACHE PATH
    "The PC build's homebrew folder (recompiled test programs)")
set(_hb_src "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever")

file(READ "${_hb_src}/homebrew/CMakeLists.txt" _hb_cmake)
string(REGEX MATCHALL "\nmhf_add_homebrew\\(([a-z0-9_]+) EXPECT \"([^\"]*)\"\\)" _hb_calls "${_hb_cmake}")
set(_hb_inc "")
set(_hb_libs "")
set(_hb_data "")
foreach(call IN LISTS _hb_calls)
    string(REGEX REPLACE "\nmhf_add_homebrew\\(([a-z0-9_]+) EXPECT \"([^\"]*)\"\\)" "\\1" name "${call}")
    string(REGEX REPLACE "\nmhf_add_homebrew\\(([a-z0-9_]+) EXPECT \"([^\"]*)\"\\)" "\\2" expect "${call}")
    set(gen "${MHF_PS5_HOMEBREW_BUILD}/generated/hb_${name}")
    set(elf "${MHF_PS5_HOMEBREW_BUILD}/${name}_psp/${name}.elf")
    if(NOT EXISTS "${gen}/hb_${name}_table.cpp" OR NOT EXISTS "${elf}")
        message(WARNING "hbtest: ${name} is not in the PC build (${MHF_PS5_HOMEBREW_BUILD}): run toolchain/b.sh pc first")
        continue()
    endif()
    file(GLOB parts "${gen}/hb_${name}_part*.cpp")
    add_library(hbgen_${name} STATIC "${gen}/hb_${name}_table.cpp" ${parts})
    target_include_directories(hbgen_${name} PRIVATE "${gen}")
    target_link_libraries(hbgen_${name} PUBLIC mhf_psp_runtime)
    target_compile_options(hbgen_${name} PRIVATE -w -O1) # as mhf_add_recompiled_program builds generated code
    list(APPEND _hb_libs hbgen_${name})
    list(APPEND _hb_data "${elf}")
    # The CMake regex's \n is the C string's \n.
    string(REPLACE "\\" "\\\\" expect_c "${expect}")
    string(APPEND _hb_inc "MHF_HB(${name}, \"${expect_c}\")\n")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/hb_programs.inc" "${_hb_inc}")
list(APPEND _hb_data "${_hb_src}/third_party/fonts/liberation-sans/LiberationSans-Regular.ttf" "${MHF_NOTO_SANS_JP}")

add_library(mhf_hb_runner STATIC hb_runner.cpp)
target_include_directories(mhf_hb_runner PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(mhf_hb_runner PUBLIC mhf_psp_runtime mhf_psp_frontend ${_hb_libs})

if(PS5)
    # What tools/build-title.sh copies into the title's testdata/ folder, one path per line.
    string(REPLACE ";" "\n" data "${_hb_data}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/testdata.txt" "${data}\n")
    add_executable(mhf_hbtest hbtest_title.cpp)
    target_compile_definitions(mhf_hbtest PRIVATE MHF_BUILD_ID="${MHF_BUILD_ID}" MHF_LOG_HOST="${MHF_LOG_HOST}")
    target_link_libraries(mhf_hbtest PRIVATE mhf_hb_runner mhf_ps5_common)
    mhf_ps5_title(mhf_hbtest)
else()
    # The PC check: the same runner, the frontend on SDL (offscreen in CI-like runs).
    set(data_dir "${CMAKE_CURRENT_BINARY_DIR}/data")
    file(MAKE_DIRECTORY "${data_dir}")
    foreach(f IN LISTS _hb_data)
        file(COPY "${f}" DESTINATION "${data_dir}")
    endforeach()
    add_executable(hbtest_pc hbtest_pc.cpp)
    target_compile_definitions(hbtest_pc PRIVATE MHF_HB_DATA="${data_dir}")
    target_link_libraries(hbtest_pc PRIVATE mhf_hb_runner)
    add_test(NAME ps5_hbtest_pc COMMAND hbtest_pc)
    set_tests_properties(ps5_hbtest_pc PROPERTIES ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;SDL_AUDIO_DRIVER=dummy" TIMEOUT 300)
endif()
