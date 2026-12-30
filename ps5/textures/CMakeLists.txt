# The disc's own textures, sharpened on the console (sharp_textures.hpp).
# SPDX-License-Identifier: GPL-3.0-or-later
add_library(mhf_ps5_textures STATIC behind.cpp disc_textures.cpp sharp_pack.cpp sharp_textures.cpp upscale_net.cpp)
# texture_making.hpp, what the game's menu and this say to each other: a header of its own.
target_include_directories(mhf_ps5_textures PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/platforms/psp/frontend)
target_compile_options(mhf_ps5_textures PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_link_libraries(mhf_ps5_textures PUBLIC mhf_ps5_setup PRIVATE mhf_psp_tools mhf_texture_pack mhf_texture_images)
if(PS5)
    target_include_directories(mhf_ps5_textures PUBLIC ${MHF_PS5_VULKAN_INCLUDE})
    target_compile_definitions(mhf_ps5_textures PRIVATE MHF_PS5_CONSOLE)
    return()
endif()
target_link_libraries(mhf_ps5_textures PUBLIC Vulkan::Vulkan)
# The network on a painted picture (with the model: 15 MB, model/README.md) and the pack; with MHF_TEST_ISO=<image> and MHF_TEST_EXE=<executable.elf> that disc's.
add_executable(test_sharp_textures tests/test_sharp_textures.cpp)
target_link_libraries(test_sharp_textures PRIVATE mhf_ps5_textures mhf_texture_pack mhf_texture_images)
add_test(NAME ps5_sharp_textures COMMAND test_sharp_textures ${CMAKE_CURRENT_SOURCE_DIR}/model/pbrify-v3.bin)
add_executable(test_behind tests/test_behind.cpp)
target_link_libraries(test_behind PRIVATE mhf_ps5_textures)
add_test(NAME ps5_sharp_behind COMMAND test_behind)
foreach(_tool upscale_try disc_sheet)
    add_executable(${_tool} EXCLUDE_FROM_ALL tests/${_tool}.cpp)
    target_link_libraries(${_tool} PRIVATE mhf_ps5_textures mhf_texture_images)
endforeach()
