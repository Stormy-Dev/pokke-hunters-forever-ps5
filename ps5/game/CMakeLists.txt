# The game title: MHForever's Freedom Unite program (target mhfu, from games/mhfu) as a PS5 title. Only when the build
# was configured with the recompiled code (-DMHF_MHFU_GENERATED=<folder> -DMHF_MHFU_PROGRAM_NAME=..., see BUILDING.md).
# SPDX-License-Identifier: GPL-3.0-or-later
if(NOT TARGET mhfu)
    return()
endif()
get_filename_component(_disc "${MHF_MHFU_GENERATED}" NAME) # user_data/generated/<DISC_ID>
# MHForever's main becomes a function the title calls (game_title.cpp); the title is its own entry point.
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/games/mhfu/host/main.cpp
             TARGET_DIRECTORY mhfu APPEND PROPERTY COMPILE_DEFINITIONS main=mhf_game_main)
target_sources(mhfu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/game_title.cpp ${CMAKE_CURRENT_SOURCE_DIR}/profiler.cpp
                            ${CMAKE_CURRENT_SOURCE_DIR}/saved_settings.cpp ${CMAKE_CURRENT_SOURCE_DIR}/tile_icon.cpp
                            ${CMAKE_CURRENT_SOURCE_DIR}/game_files.cpp)
# The tile's icon from the disc (tile_icon.cpp): the ISO reader and stb (its implementation is the frontend's).
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/tile_icon.cpp ${CMAKE_CURRENT_SOURCE_DIR}/game_files.cpp TARGET_DIRECTORY mhfu APPEND PROPERTY INCLUDE_DIRECTORIES
             ${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/platforms/psp/tools ${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/third_party/stb)
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/game_title.cpp TARGET_DIRECTORY mhfu APPEND PROPERTY
             COMPILE_DEFINITIONS MHF_BUILD_ID="${MHF_BUILD_ID}" MHF_DISC_ID="${_disc}")
target_link_libraries(mhfu PRIVATE mhf_ps5_common)
mhf_ps5_title(mhfu)

# The fonts the runtime and the menus draw with (free fonts, MHForever's own), in the title's testdata/fonts.
set(_fonts "${CMAKE_CURRENT_BINARY_DIR}/fonts")
file(MAKE_DIRECTORY "${_fonts}")
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/third_party/fonts/liberation-sans/LiberationSans-Regular.ttf"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/third_party/fonts/liberation-sans/LICENSE" DESTINATION "${_fonts}")
file(COPY "${MHF_NOTO_SANS_JP}" DESTINATION "${_fonts}")
# Kaneda's HD text (the boot character map and glyph sheets, a built-in texture pack, about 27 MB); THIRD_PARTY.md.
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/assets/hd-text/" DESTINATION "${_fonts}/hd-text")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/testdata.txt" "${_fonts}\n")
