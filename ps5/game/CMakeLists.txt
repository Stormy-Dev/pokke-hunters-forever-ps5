# The game title: MHForever's Freedom Unite program (target mhfu, from games/mhfu) as a PS5 title. Only when the build
# was configured with the recompiled code (-DMHF_MHFU_GENERATED=<folder> -DMHF_MHFU_PROGRAM_NAME=..., see BUILDING.md), or to
# load it from a game module (-DMHF_MHFU_MODULE=ON).
# SPDX-License-Identifier: GPL-3.0-or-later
if(NOT TARGET mhfu)
    return()
endif()
if(MHF_MHFU_MODULE)
    set(_discs ${MHF_MHFU_DISC}) # one or several, no recompiled code in here: the game module brings it (mhforever/docs/24-game-module.md)
    # The app translates the code itself, from the player's disc. The other way is never for a package for players.
    option(MHF_PS5_DEV_MODULE "Take the game's code from a module made on a PC (title_code.hpp), for development only" OFF)
    if(NOT MHF_PS5_DEV_MODULE)
        if(NOT TARGET mhfu_game_code)
            message(FATAL_ERROR "this MHForever cannot translate the game itself (games/mhfu/direct); for development: MHF_CMAKE_ARGS=-DMHF_PS5_DEV_MODULE=ON")
        endif()
        target_link_libraries(mhfu PRIVATE mhfu_game_code)
        set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/title_code.cpp TARGET_DIRECTORY mhfu APPEND PROPERTY COMPILE_DEFINITIONS MHF_WITH_DIRECT_CODE)
    endif()
    set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/game_title.cpp ${CMAKE_CURRENT_SOURCE_DIR}/title_code.cpp TARGET_DIRECTORY mhfu APPEND PROPERTY COMPILE_DEFINITIONS MHF_WITH_GAME_MODULE)
    set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/game_title.cpp ${CMAKE_CURRENT_SOURCE_DIR}/title_code.cpp TARGET_DIRECTORY mhfu APPEND PROPERTY INCLUDE_DIRECTORIES
                 ${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/games/mhfu/host)
else()
    get_filename_component(_discs "${MHF_MHFU_GENERATED}" NAME) # user_data/generated/<DISC_ID>
endif()
# MHForever's main becomes a function the title calls (game_title.cpp); the title is its own entry point.
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/games/mhfu/host/main.cpp
             TARGET_DIRECTORY mhfu APPEND PROPERTY COMPILE_DEFINITIONS main=mhf_game_main)
target_sources(mhfu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/game_title.cpp ${CMAKE_CURRENT_SOURCE_DIR}/profiler.cpp
                            ${CMAKE_CURRENT_SOURCE_DIR}/saved_settings.cpp ${CMAKE_CURRENT_SOURCE_DIR}/tile_icon.cpp
                            ${CMAKE_CURRENT_SOURCE_DIR}/tile_refresh.cpp ${CMAKE_CURRENT_SOURCE_DIR}/title_code.cpp)
# The tile's icon from the player's texture pack (tile_icon.cpp): MHForever's reader of packs and their pictures.
target_link_libraries(mhfu PRIVATE mhf_texture_pack mhf_texture_images)
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/game_title.cpp TARGET_DIRECTORY mhfu APPEND PROPERTY
             COMPILE_DEFINITIONS MHF_BUILD_ID="${MHF_BUILD_ID}")
# The releases this package plays.
set(_games "")
foreach(_disc IN LISTS _discs)
    string(APPEND _games "    \"${_disc}\",\n")
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/games/ps5_games.hpp CONTENT
     "// Made by CMake.\n#pragma once\nnamespace mhf::ps5 {\ninline constexpr const char *kGames[] = {\n${_games}};\n}\n" @ONLY)
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/game_title.cpp TARGET_DIRECTORY mhfu APPEND PROPERTY INCLUDE_DIRECTORIES
             ${CMAKE_CURRENT_BINARY_DIR}/games ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mhfu PRIVATE mhf_ps5_common)
target_link_libraries(mhfu PRIVATE mhf_ps5_setup mhf_ps5_textures)
mhf_ps5_title(mhfu)

# The fonts the runtime and the menus draw with (free fonts, MHForever's own), in the title's testdata/fonts.
set(_fonts "${CMAKE_CURRENT_BINARY_DIR}/fonts")
file(MAKE_DIRECTORY "${_fonts}")
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/third_party/fonts/liberation-sans/LiberationSans-Regular.ttf"
          "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/third_party/fonts/liberation-sans/LICENSE" DESTINATION "${_fonts}")
file(COPY "${MHF_NOTO_SANS_JP}" DESTINATION "${_fonts}")
# Kaneda's HD text (the boot character map and glyph sheets, a built-in texture pack, about 27 MB); THIRD_PARTY.md.
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../../mhforever/assets/hd-text/" DESTINATION "${_fonts}/hd-text")
# The network that sharpens the disc's textures (ps5/textures), 15 MB.
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/../textures/model/pbrify-v3.bin" "${CMAKE_CURRENT_SOURCE_DIR}/../textures/model/bhi-small.bin" "${CMAKE_CURRENT_SOURCE_DIR}/../textures/model/LICENSE" DESTINATION "${_fonts}/model")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/testdata.txt" "${_fonts}\n")
