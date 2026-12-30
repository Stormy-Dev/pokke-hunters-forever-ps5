# The setup screen: what the app shows while it finds the player's disc image and translates the game (setup_screen.hpp).
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Part of the PS5 build and of the PC checks. Alone, on any computer (no SDL, no Vulkan, no container):
#   cmake -G Ninja -S ps5/setup -B <build> -DMHF_DIR=<MHForever> && cmake --build <build> --target test_setup test_setup_flow setup_preview
#   <build>/test_setup <MHForever>/third_party/fonts/liberation-sans
cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(MHForeverPS5Setup C CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    enable_testing()
    foreach(_off IN ITEMS MHF_WITH_SDL MHF_VULKAN MHF_BUILD_LAUNCHER MHF_BUILD_TESTS)
        set(${_off} OFF CACHE BOOL "" FORCE)
    endforeach()
    set(MHF_PSPDEV "/none" CACHE PATH "" FORCE)
    set(MHF_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever" CACHE PATH "MHForever's source")
    add_subdirectory(${MHF_DIR} mhforever EXCLUDE_FROM_ALL)
else()
    set(MHF_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever")
endif()

add_library(mhf_ps5_setup STATIC setup_languages.cpp setup_text.cpp setup_model.cpp setup_art.cpp setup_scene.cpp setup_draw.cpp setup_screen.cpp setup_flow.cpp start_guard.cpp setup_demo.cpp)
target_include_directories(mhf_ps5_setup PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../host)
target_compile_options(mhf_ps5_setup PRIVATE -Wall -Wextra -Werror=switch) # an error code without a text does not build
target_link_libraries(mhf_ps5_setup PUBLIC mhf_core mhf_psp_setup PRIVATE mhf_overlay mhf_psp_tools)
if(PS5)
    target_sources(mhf_ps5_setup PRIVATE ps5_setup_screen.cpp)
    target_link_libraries(mhf_ps5_setup PRIVATE mhf_ps5_host)
    return()
endif()

find_package(Threads REQUIRED)
target_link_libraries(mhf_ps5_setup PUBLIC Threads::Threads)
add_executable(test_setup tests/test_setup.cpp)
target_include_directories(test_setup PRIVATE ../host)
target_link_libraries(test_setup PRIVATE mhf_ps5_setup)
add_test(NAME ps5_setup_screen COMMAND test_setup ${MHF_DIR}/third_party/fonts/liberation-sans)
add_executable(test_setup_flow tests/test_setup_flow.cpp)
target_include_directories(test_setup_flow PRIVATE ../host ${MHF_DIR}/tests/support)
target_link_libraries(test_setup_flow PRIVATE mhf_ps5_setup)
if(TARGET mhfu_game_code) # with MHF_TEST_ISO=<image>: that disc is translated, as on the console
    target_sources(test_setup_flow PRIVATE ../game/title_code.cpp)
    target_include_directories(test_setup_flow PRIVATE ../game)
    target_compile_definitions(test_setup_flow PRIVATE MHF_WITH_DIRECT_CODE)
    target_link_libraries(test_setup_flow PRIVATE mhfu_game_code)
endif()
add_test(NAME ps5_setup_flow COMMAND test_setup_flow)
# Every page as a picture, to look at (never committed: with a disc they have the game's own pictures).
add_executable(setup_preview EXCLUDE_FROM_ALL tests/setup_preview.cpp ../game/tests/stb_impl.cpp)
target_include_directories(setup_preview PRIVATE ${MHF_DIR}/third_party/stb)
target_link_libraries(setup_preview PRIVATE mhf_ps5_setup)
