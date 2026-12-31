# MHForever-PS5: the PS5 titles, built on MHForever (../mhforever) with the PS5 Payload SDK toolchain.
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Every title is a static library with `extern "C" int mhf_title_main(data_dir, title_dir)`; tools/build-title.sh links it
# with the shell (shell/main.c), RADV and the SDK into eboot.bin. A title's executable target here only exists to tell
# that script its link line: its RULE_LAUNCH_LINK (tools/capture-link.sh) writes the objects and archives CMake would
# link into <target>.link and makes no executable.
cmake_minimum_required(VERSION 3.20)
project(MHForeverPS5 C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
add_compile_options(-ffp-contract=off -fno-fast-math)

if(NOT PS5)
    # The PC checks of the PS5 parts (toolchain/b.sh ps5-pc-check): MHForever with SDL, the PS5 host's console-free
    # parts against the system's Vulkan loader (lavapipe), and the homebrew runner of ps5/hbtest.
    enable_testing()
    set(MHF_BUILD_LAUNCHER OFF CACHE BOOL "" FORCE)
    set(MHF_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(MHF_PSPDEV "/none" CACHE PATH "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../mhforever mhforever)
    find_package(Vulkan REQUIRED)
    add_executable(test_ps5_host_parts host/tests/test_ps5_host_parts.cpp host/pad_map.cpp host/pad_seats.cpp host/audio_queue.cpp
                   host/vk_presenter.cpp host/frame_pump.cpp)
    target_include_directories(test_ps5_host_parts PRIVATE host ${CMAKE_CURRENT_SOURCE_DIR}/../mhforever/core)
    target_link_libraries(test_ps5_host_parts PRIVATE mhf_core Vulkan::Vulkan)
    add_test(NAME ps5_host_parts COMMAND test_ps5_host_parts)
    add_executable(test_saved_settings game/tests/test_saved_settings.cpp game/saved_settings.cpp)
    target_include_directories(test_saved_settings PRIVATE game)
    add_test(NAME ps5_saved_settings COMMAND test_saved_settings)
    # The game's original icon from a texture pack: made of painted pictures; with MHF_TILE_ICON_PACK=<folder or ZIP> it also
    # writes the icon of a real pack to MHF_TILE_ICON_OUT (to look at, never committed).
    # Its way to the tile (tile_refresh.cpp, tile/tile_helper.c) against a made-up ShadowMountPlus and loader.
    add_executable(tile_helper_test game/tile/tile_helper.c)
    target_compile_options(tile_helper_test PRIVATE -std=gnu11 -Wall -Wextra -Werror)
    target_compile_definitions(tile_helper_test PRIVATE MHF_TILE_TEST)
    add_executable(test_tile_icon game/tests/test_tile_icon.cpp game/tile_icon.cpp game/tile_refresh.cpp)
    find_package(Threads REQUIRED)
    target_include_directories(test_tile_icon PRIVATE game ${CMAKE_CURRENT_SOURCE_DIR}/../mhforever/tests/support)
    target_link_libraries(test_tile_icon PRIVATE mhf_texture_pack mhf_texture_images Threads::Threads)
    add_test(NAME ps5_tile_icon COMMAND test_tile_icon $<TARGET_FILE:tile_helper_test>)
    add_subdirectory(setup)
    add_subdirectory(textures)
    add_subdirectory(hbtest)
    return()
endif()

set(MHF_WITH_SDL OFF CACHE BOOL "" FORCE)
set(MHF_BUILD_LAUNCHER OFF CACHE BOOL "" FORCE)
set(MHF_BUILD_TESTS ON CACHE BOOL "" FORCE)
set(MHF_FFMPEG bundled CACHE STRING "" FORCE)
# The homebrew tests run mhf_recomp at build time, which a cross build cannot: ps5/hbtest takes them from the PC build.
set(MHF_PSPDEV "/none" CACHE PATH "" FORCE)
set(MHF_DNS_FALLBACK ON CACHE BOOL "" FORCE)
# MHForever's frontend runs on the PS5 host (host/ps5_host.cpp) through core/host/host.hpp.
set(MHF_HOST_LIBRARY mhf_ps5_host CACHE STRING "" FORCE)
option(MHF_PS5_MODULE_ONLY "Only what a game module needs (tools/build-module.sh): no titles, and no graphics driver to build them with" OFF)
if(MHF_PS5_MODULE_ONLY)
    set(MHF_VULKAN OFF CACHE BOOL "" FORCE)
    set(MHF_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../mhforever mhforever)
    return()
endif()
# The Vulkan headers that match the RADV archive the titles link; MHForever's Vulkan renderer is built with them.
set(MHF_PS5_VULKAN_INCLUDE "$ENV{PS5_VULKAN_DIR}/.deps/native/radv-release/include" CACHE PATH "Vulkan headers for RADV")
if(NOT EXISTS "${MHF_PS5_VULKAN_INCLUDE}/vulkan/vulkan.h")
    message(FATAL_ERROR "no vulkan/vulkan.h in ${MHF_PS5_VULKAN_INCLUDE} (set PS5_VULKAN_DIR)")
endif()
set(MHF_VULKAN_INCLUDE "${MHF_PS5_VULKAN_INCLUDE}" CACHE PATH "" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../mhforever mhforever)

# The PS5 host: picture (Vulkan on VideoOut), DualSense, AudioOut. The console calls are in shell/pad.c and RADV, which
# tools/build-title.sh links.
add_library(mhf_ps5_host STATIC host/ps5_host.cpp host/pad_map.cpp host/pad_seats.cpp host/audio_queue.cpp host/vk_presenter.cpp
            host/frame_pump.cpp host/vk_display_surface.cpp)
target_include_directories(mhf_ps5_host PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/host ${CMAKE_CURRENT_SOURCE_DIR}/../mhforever/core
                           ${MHF_PS5_VULKAN_INCLUDE})
target_link_libraries(mhf_ps5_host PUBLIC mhf_core)

# A title's log (file + UDP, stdout/stderr as lines).
add_library(mhf_ps5_common STATIC common/title_log.cpp)
target_include_directories(mhf_ps5_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/common)

set(MHF_PS5_TOOLS ${CMAKE_CURRENT_SOURCE_DIR}/tools)

# A title's link line, captured instead of linked (see above).
function(mhf_ps5_title target)
    set_target_properties(${target} PROPERTIES
        RULE_LAUNCH_LINK "${MHF_PS5_TOOLS}/capture-link.sh ${CMAKE_CURRENT_BINARY_DIR}/${target}.link"
        SUFFIX ".elf")
endfunction()

# An MHForever test program as a library for the diag title: its sources, main renamed to mhf_diag_<test>_main, the
# rest of its build settings as they are. A compile definition that names a file or folder of the source tree
# (MHF_FONT_DIR="…") is pointed at the copy that tools/build-title.sh puts under the title's testdata/ folder: pass
# PATHS <definition> <path in the source tree> ...
set(MHF_PS5_TITLE_DIR "/data/homebrew/PPSA20010" CACHE STRING "Where the diag title is installed on the console")
set(MHF_DIAG_TESTS "" CACHE INTERNAL "")
set(MHF_DIAG_DATA "" CACHE INTERNAL "")
function(mhf_diag_test test)
    cmake_parse_arguments(arg "" "" "PATHS;EXCLUDE" ${ARGN})
    if(NOT TARGET ${test})
        message(WARNING "diag: no test ${test}")
        return()
    endif()
    get_target_property(dir ${test} SOURCE_DIR)
    get_target_property(sources ${test} SOURCES)
    set(own "")
    foreach(s IN LISTS sources)
        if(NOT IS_ABSOLUTE "${s}")
            set(s "${dir}/${s}")
        endif()
        set(skip FALSE)
        foreach(e IN LISTS arg_EXCLUDE)
            if(s MATCHES "${e}$")
                set(skip TRUE)
            endif()
        endforeach()
        if(NOT skip)
            list(APPEND own "${s}")
        endif()
    endforeach()
    set(lib diag_${test})
    add_library(${lib} STATIC ${own})
    foreach(p INCLUDE_DIRECTORIES COMPILE_OPTIONS)
        get_target_property(v ${test} ${p})
        if(v)
            set_property(TARGET ${lib} PROPERTY ${p} "${v}")
        endif()
    endforeach()
    get_target_property(v ${test} LINK_LIBRARIES)
    if(v)
        target_link_libraries(${lib} PUBLIC ${v})
    endif()
    get_target_property(defs ${test} COMPILE_DEFINITIONS)
    if(NOT defs)
        set(defs "")
    endif()
    while(arg_PATHS)
        list(POP_FRONT arg_PATHS name path)
        list(FILTER defs EXCLUDE REGEX "^${name}=")
        get_filename_component(leaf "${path}" NAME)
        list(APPEND defs "${name}=\"${MHF_PS5_TITLE_DIR}/testdata/${leaf}\"")
        set(MHF_DIAG_DATA ${MHF_DIAG_DATA} "${path}" CACHE INTERNAL "")
    endwhile()
    list(APPEND defs main=mhf_diag_${test}_main)
    set_property(TARGET ${lib} PROPERTY COMPILE_DEFINITIONS "${defs}")
    set(MHF_DIAG_TESTS ${MHF_DIAG_TESTS} ${test} CACHE INTERNAL "")
endfunction()

add_subdirectory(setup)
add_subdirectory(textures)
add_subdirectory(diag)
add_subdirectory(hostprobe)
add_subdirectory(hdrprobe)
add_subdirectory(hbtest)
add_subdirectory(game)
