# Freedom Unite module (docs/06-mhfu-module.md).

# Game file-system helpers for local assets and developer tools (DATA.BIN container, overlay headers).
add_library(mhf_mhfu_data STATIC wiki/wiki_extract.cpp)
target_include_directories(mhf_mhfu_data PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tools ${CMAKE_CURRENT_SOURCE_DIR}/wiki)
target_link_libraries(mhf_mhfu_data PUBLIC mhf_psp_tools)
mhf_target_warnings(mhf_mhfu_data)

# Developer-only: extracts code overlays from the developer's own ISO (docs/04-recompiler.md §4).
add_executable(mhfu_extract_overlays tools/extract_overlays.cpp)
target_link_libraries(mhfu_extract_overlays PRIVATE mhf_mhfu_data mhf_psp_tools psprecomp_core)
mhf_target_warnings(mhfu_extract_overlays)

# Developer-only: finds the place of the poison's damage for prepare.py; the same search as in direct/.
add_library(mhfu_poison_write STATIC tools/poison_write.cpp)
target_include_directories(mhfu_poison_write PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tools)
mhf_target_warnings(mhfu_poison_write)
add_executable(mhfu_find_poison tools/find_poison.cpp)
target_link_libraries(mhfu_find_poison PRIVATE mhfu_poison_write)
mhf_target_warnings(mhfu_find_poison)

add_subdirectory(direct)

add_library(mhf_game_mhfu INTERFACE)
target_link_libraries(mhf_game_mhfu INTERFACE mhf_psp mhf_mhfu_data)

# Numbers for the checksums of the game modules (docs/24-game-module.md).
set(mhfu_formats ${CMAKE_CURRENT_SOURCE_DIR}/module_formats.txt)

# The usual program holds the recompiled code. With this it holds none and loads it at start from a file of its own, the
# game module mhfu-<disc>.so (docs/24-game-module.md): for systems whose packages must not carry code made from a disc.
option(MHF_MHFU_MODULE "Build the Freedom Unite program without recompiled code: it loads a game module" OFF)

if(MHF_BUILD_TESTS OR (MHF_MHFU_MODULE AND NOT CMAKE_CROSSCOMPILING))
    # Writes a release's region data header from its region map alone, without a disc.
    add_executable(mhfu_test_region_data tests/prepare_region_data.cpp)
    target_link_libraries(mhfu_test_region_data PRIVATE mhf_psp_recomp)
    mhf_target_warnings(mhfu_test_region_data)
endif()
if(MHF_BUILD_TESTS)
    # The runtime scenarios need region metadata, not a recompiled executable or an ISO. It is made by a program that
    # runs during the build, so not when building for another system (Android).
    file(GLOB gathering_region_maps CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/regions/*/symbols.toml)
    set(gathering_test_discs ULES01213 ULUS10391 ULJM05500 ULJM05500-FUC unmapped)
    if(CMAKE_CROSSCOMPILING)
        set(gathering_test_discs "")
    endif()
    foreach(disc IN LISTS gathering_test_discs)
        set(test_region ${disc})
        if(disc STREQUAL "unmapped")
            set(test_region ULES01213)
        endif()
        set(test_data ${CMAKE_CURRENT_BINARY_DIR}/test-regions/${disc})
        set(test_header ${test_data}/mhfu_region_data.hpp)
        add_custom_command(OUTPUT ${test_header}
            COMMAND mhfu_test_region_data ${CMAKE_CURRENT_SOURCE_DIR}/regions/${test_region}/symbols.toml ${test_data} ${disc}
            DEPENDS mhfu_test_region_data ${gathering_region_maps})
        set(test_name test_mhfu_gathering_runtime_${disc})
        add_executable(${test_name} tests/test_gathering_runtime.cpp host/gathering.cpp ../shared/hold_to_gather.cpp ../shared/gathering_logic.cpp
            host/gathering_art.cpp ${test_header})
        target_include_directories(${test_name} PRIVATE host ${test_data} ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(${test_name} PRIVATE mhf_psp_runtime mhf_core)
        mhf_target_warnings(${test_name})
        add_test(NAME mhfu_gathering_runtime_${disc} COMMAND ${test_name})
        if(NOT disc STREQUAL "unmapped")
            set(damage_test test_mhfu_damage_${disc})
            add_executable(${damage_test} tests/test_damage.cpp ${test_header})
            target_include_directories(${damage_test} PRIVATE host ${test_data}
                                       ${PROJECT_SOURCE_DIR}/platforms/psp/frontend ${PROJECT_SOURCE_DIR}/tests/support)
            target_compile_definitions(${damage_test} PRIVATE MHF_FONT_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts/liberation-sans")
            target_link_libraries(${damage_test} PRIVATE mhf_psp_runtime mhf_overlay)
            mhf_target_warnings(${damage_test})
            add_test(NAME mhfu_damage_${disc} COMMAND ${damage_test})
        endif()
    endforeach()
    # One program for several releases (docs/24-game-module.md): the same tests built once, run for each disc.
    if(NOT CMAKE_CROSSCOMPILING)
        set(choice_discs ULUS10391 ULES01213)
        set(choice_data ${CMAKE_CURRENT_BINARY_DIR}/test-regions/choice)
        set(choice_header ${choice_data}/mhfu_region_data.hpp)
        list(TRANSFORM choice_discs PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/regions/ OUTPUT_VARIABLE choice_maps)
        list(TRANSFORM choice_maps APPEND /symbols.toml)
        add_custom_command(OUTPUT ${choice_header}
            COMMAND mhfu_test_region_data --choice ${choice_data} ${choice_maps}
            DEPENDS mhfu_test_region_data ${gathering_region_maps})
        add_executable(test_mhfu_gathering_runtime_choice tests/test_gathering_runtime.cpp host/gathering.cpp ../shared/hold_to_gather.cpp
            ../shared/gathering_logic.cpp host/gathering_art.cpp ${choice_header})
        add_executable(test_mhfu_damage_choice tests/test_damage.cpp ${choice_header})
        target_include_directories(test_mhfu_damage_choice PRIVATE ${PROJECT_SOURCE_DIR}/platforms/psp/frontend)
        target_compile_definitions(test_mhfu_damage_choice PRIVATE MHF_FONT_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts/liberation-sans")
        target_link_libraries(test_mhfu_damage_choice PRIVATE mhf_overlay)
        add_executable(test_mhfu_horn_songs_choice tests/test_horn_songs.cpp host/horn_songs.cpp ${choice_header})
        foreach(name gathering_runtime damage horn_songs)
            target_include_directories(test_mhfu_${name}_choice PRIVATE host ${choice_data} ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_mhfu_${name}_choice PRIVATE mhf_psp_runtime mhf_core)
            mhf_target_warnings(test_mhfu_${name}_choice)
            foreach(disc IN LISTS choice_discs)
                add_test(NAME mhfu_${name}_choice_${disc} COMMAND test_mhfu_${name}_choice ${disc})
            endforeach()
        endforeach()
    endif()
    add_executable(test_mhfu_gathering_game_art tests/test_gathering_game_art.cpp host/gathering_game_art.cpp)
    target_include_directories(test_mhfu_gathering_game_art PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_mhfu_gathering_game_art PRIVATE mhf_mhfu_data mhf_psp_tools mhf_core mhf_texture_pack mhf_texture_images)
    mhf_target_warnings(test_mhfu_gathering_game_art)
    add_test(NAME mhfu_gathering_game_art COMMAND test_mhfu_gathering_game_art)
    add_executable(test_mhfu_gathering_art tests/test_gathering_art.cpp host/gathering_art.cpp)
    target_include_directories(test_mhfu_gathering_art PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_mhfu_gathering_art PRIVATE mhf_core)
    mhf_target_warnings(test_mhfu_gathering_art)
    add_test(NAME mhfu_gathering_art COMMAND test_mhfu_gathering_art)
    add_executable(test_mhfu_gathering tests/test_gathering.cpp ../shared/gathering_logic.cpp)
    target_include_directories(test_mhfu_gathering PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_gathering)
    add_test(NAME mhfu_gathering COMMAND test_mhfu_gathering)
    add_executable(test_mhfu_loadouts tests/test_loadouts.cpp host/loadout_logic.cpp)
    target_include_directories(test_mhfu_loadouts PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_loadouts)
    add_test(NAME mhfu_loadouts COMMAND test_mhfu_loadouts)
    add_executable(test_mhfu_weapon_tree tests/test_weapon_tree.cpp host/weapon_tree_logic.cpp)
    target_include_directories(test_mhfu_weapon_tree PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_weapon_tree)
    add_test(NAME mhfu_weapon_tree COMMAND test_mhfu_weapon_tree)
    add_executable(test_mhfu_sharpness tests/test_sharpness.cpp ../shared/sharpness_logic.cpp)
    target_include_directories(test_mhfu_sharpness PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_sharpness)
    add_test(NAME mhfu_sharpness COMMAND test_mhfu_sharpness)
    # The widest picture for where the game is (host/wide_place.hpp). No game data.
    add_executable(test_mhfu_wide_place tests/test_wide_place.cpp)
    target_include_directories(test_mhfu_wide_place PRIVATE host)
    mhf_target_warnings(test_mhfu_wide_place)
    add_test(NAME mhfu_wide_place COMMAND test_mhfu_wide_place)
    add_executable(test_mhfu_monster_health tests/test_monster_health.cpp host/monster_health_logic.cpp)
    target_include_directories(test_mhfu_monster_health PRIVATE host ${PROJECT_SOURCE_DIR}/core ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_monster_health)
    add_test(NAME mhfu_monster_health COMMAND test_mhfu_monster_health)
    add_executable(test_mhfu_fight_bot tests/test_fight_bot.cpp host/fight_bot_logic.cpp)
    target_include_directories(test_mhfu_fight_bot PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_fight_bot)
    add_test(NAME mhfu_fight_bot COMMAND test_mhfu_fight_bot)
    add_executable(test_mhfu_look_bot tests/test_look_bot.cpp)
    target_include_directories(test_mhfu_look_bot PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_look_bot)
    add_test(NAME mhfu_look_bot COMMAND test_mhfu_look_bot)
    add_executable(test_mhfu_logic_rate tests/test_logic_rate.cpp)
    target_include_directories(test_mhfu_logic_rate PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_logic_rate)
    add_test(NAME mhfu_logic_rate COMMAND test_mhfu_logic_rate)
    add_executable(test_mhfu_boot_list tests/test_boot_list.cpp)
    target_include_directories(test_mhfu_boot_list PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_boot_list)
    add_test(NAME mhfu_boot_list COMMAND test_mhfu_boot_list)
    add_executable(test_mhfu_game_menu tests/test_game_menu.cpp)
    target_include_directories(test_mhfu_game_menu PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_game_menu)
    add_test(NAME mhfu_game_menu COMMAND test_mhfu_game_menu)
    add_executable(test_mhfu_players tests/test_players.cpp)
    target_include_directories(test_mhfu_players PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_mhfu_players)
    add_test(NAME mhfu_players COMMAND test_mhfu_players)
    add_executable(test_mhfu_profiles tests/test_profiles.cpp)
    target_include_directories(test_mhfu_profiles PRIVATE host ${PROJECT_SOURCE_DIR}/tests/support)
    find_package(Threads REQUIRED)
    target_link_libraries(test_mhfu_profiles PRIVATE Threads::Threads)
    mhf_target_warnings(test_mhfu_profiles)
    add_test(NAME mhfu_profiles COMMAND test_mhfu_profiles)
    add_executable(test_mhfu_wiki tests/test_wiki.cpp)
    target_include_directories(test_mhfu_wiki PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_mhfu_wiki PRIVATE mhf_mhfu_data)
    mhf_target_warnings(test_mhfu_wiki)
    add_test(NAME mhfu_wiki COMMAND test_mhfu_wiki)
    add_executable(test_mhfu_data_bin tests/test_data_bin.cpp)
    target_include_directories(test_mhfu_data_bin PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_mhfu_data_bin PRIVATE mhf_mhfu_data)
    mhf_target_warnings(test_mhfu_data_bin)
    add_test(NAME mhfu_data_bin COMMAND test_mhfu_data_bin)

    if(TARGET mhfu_direct AND NOT CMAKE_CROSSCOMPILING)
        # The program's own loader with a made-up release.
        set(test_data ${CMAKE_CURRENT_BINARY_DIR}/test-regions/ULUS10391)
        file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/test-releases/mhfu_module_releases.hpp
            CONTENT "// Made by CMake.\n#pragma once\n#define MHF_MHFU_RELEASES {\"test\", \"ULUS10391\", \"\", 1u}\n" @ONLY)
        add_executable(test_mhfu_load_module tests/test_load_module.cpp host/module_programs.cpp ${test_data}/mhfu_region_data.hpp)
        target_include_directories(test_mhfu_load_module PRIVATE host ${test_data} ${CMAKE_CURRENT_BINARY_DIR}/test-releases
                                   ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_mhfu_load_module PRIVATE mhfu_direct)
        mhf_target_warnings(test_mhfu_load_module)
        add_test(NAME mhfu_load_module COMMAND test_mhfu_load_module)
    endif()

    # Fails when the checksum of a release's game module is not the last one in module_formats.txt: a change that makes every
    # player's module an old one is made knowingly.
    foreach(disc ULUS10391 ULES01213)
        list(JOIN MHF_MODULE_ABI_FILES "|" module_files)
        add_test(NAME mhfu_module_format_${disc} COMMAND ${CMAKE_COMMAND} -DDISC=${disc} -DFORMATS=${mhfu_formats}
            "-DFILES=${module_files}|${MHF_CODE_VERSION_DIR}/code_version.txt|${CMAKE_CURRENT_SOURCE_DIR}/regions/${disc}/symbols.toml"
            "-DFLAGS=${MHF_MODULE_CODE_FLAGS}" -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_module_formats.cmake)
    endforeach()

    add_executable(test_mhfu_poison_write tests/test_poison_write.cpp)
    target_include_directories(test_mhfu_poison_write PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_mhfu_poison_write PRIVATE mhfu_poison_write)
    mhf_target_warnings(test_mhfu_poison_write)
    add_test(NAME mhfu_poison_write COMMAND test_mhfu_poison_write)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND AND NOT CMAKE_CROSSCOMPILING)
        add_test(NAME mhfu_poison_map COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_poison_map.py $<TARGET_FILE:mhfu_find_poison>)
    endif()

    add_executable(test_mhfu_region_maps tests/test_region_maps.cpp)
    target_include_directories(test_mhfu_region_maps PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_compile_definitions(test_mhfu_region_maps PRIVATE MHF_MHFU_REGIONS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/regions")
    target_link_libraries(test_mhfu_region_maps PRIVATE mhf_psp_recomp)
    mhf_target_warnings(test_mhfu_region_maps)
    add_test(NAME mhfu_region_maps COMMAND test_mhfu_region_maps)
endif()

# The game itself, built from code recompiled on the developer's machine (never committed, CONTRIBUTING.md).
# Prepare it with games/mhfu/tools/prepare.py, then configure with -DMHF_MHFU_GENERATED=<that folder>.
set(MHF_MHFU_GENERATED "" CACHE PATH "Folder with mhf_recomp output for Freedom Unite (developer-only)")
if(MHF_MHFU_GENERATED)
    file(GLOB mhfu_generated_sources CONFIGURE_DEPENDS ${MHF_MHFU_GENERATED}/*.cpp)
    # The generated code is its own library, compiled only against the stable ABI headers, so that host-side changes
    # (frontend, SDL, options) never force the long rebuild of the game code.
    if(MSVC)
        # Debug info (/Zi) and /O2 push the compiler out of heap on the largest generated files; this directory only.
        string(REGEX REPLACE "/Zi|/O2|/Ob[0-9]" "" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
        string(REGEX REPLACE "/Zi|/O2|/Ob[0-9]" "" CMAKE_CXX_FLAGS_RELEASE "${CMAKE_CXX_FLAGS_RELEASE}")
    endif()
    add_library(mhfu_generated STATIC ${mhfu_generated_sources})
    target_include_directories(mhfu_generated PRIVATE ${MHF_MHFU_GENERATED})
    target_link_libraries(mhfu_generated PRIVATE mhf_psp_runtime)
    if(MSVC)
        target_compile_options(mhfu_generated PRIVATE /w /bigobj /O1)
        # A few huge generated files (several MB) make the optimizer use tens of GB, or run out of heap. Build those
        # without optimization (still fast enough: the hot code lives in the other parts).
        foreach(src ${mhfu_generated_sources})
            file(SIZE ${src} src_size)
            if(src_size GREATER 5000000)
                set_source_files_properties(${src} PROPERTIES COMPILE_OPTIONS /Od)
            endif()
        endforeach()
    else()
        target_compile_options(mhfu_generated PRIVATE -w -O1)
    endif()
endif()
if(MHF_MHFU_GENERATED OR MHF_MHFU_MODULE)
    set(mhfu_region_dir ${MHF_MHFU_GENERATED}) # with mhfu_region_data.hpp
    set(mhfu_code mhfu_generated)
    if(MHF_MHFU_MODULE)
        set(MHF_MHFU_DISC "ULUS10391" CACHE STRING "With MHF_MHFU_MODULE: the release the program plays (a folder of games/mhfu/regions), or several (\"ULUS10391;ULES01213\"): the disc image then says which")
        set(MHF_MHFU_REGION_DATA "" CACHE PATH "Cross builds with MHF_MHFU_MODULE: folder with mhfu_region_data.hpp, made by mhfu_test_region_data (several releases: with --choice)")
        list(LENGTH MHF_MHFU_DISC mhfu_disc_count)
        if(mhfu_disc_count GREATER 1 AND "ULJM05500-FUC" IN_LIST MHF_MHFU_DISC)
            message(FATAL_ERROR "FUComplete's disc has the Japanese release's product code: it needs a program of its own")
        endif()
        set(mhfu_disc_maps "")
        foreach(disc IN LISTS MHF_MHFU_DISC)
            list(APPEND mhfu_disc_maps ${CMAKE_CURRENT_SOURCE_DIR}/regions/${disc}/symbols.toml)
        endforeach()
        if(MHF_MHFU_REGION_DATA)
            set(mhfu_region_dir ${MHF_MHFU_REGION_DATA})
        elseif(CMAKE_CROSSCOMPILING)
            message(FATAL_ERROR "MHF_MHFU_MODULE in a cross build needs MHF_MHFU_REGION_DATA")
        else()
            file(GLOB mhfu_region_maps CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/regions/*/symbols.toml)
            if(mhfu_disc_count GREATER 1)
                set(mhfu_region_dir ${CMAKE_CURRENT_BINARY_DIR}/region/choice)
                set(mhfu_region_args --choice ${mhfu_region_dir} ${mhfu_disc_maps})
            else()
                set(mhfu_region_dir ${CMAKE_CURRENT_BINARY_DIR}/region/${MHF_MHFU_DISC})
                set(mhfu_region_args ${mhfu_disc_maps} ${mhfu_region_dir} ${MHF_MHFU_DISC})
            endif()
            add_custom_command(OUTPUT ${mhfu_region_dir}/mhfu_region_data.hpp
                COMMAND mhfu_test_region_data ${mhfu_region_args}
                COMMAND ${CMAKE_COMMAND} -E touch ${mhfu_region_dir}/mhfu_region_data.hpp
                DEPENDS mhfu_test_region_data ${mhfu_region_maps})
        endif()
        set(mhfu_code mhfu_direct) # with mhf_psp_module
        if(MHF_MHFU_GENERATED)
            get_filename_component(mhfu_generated_disc ${MHF_MHFU_GENERATED} NAME)
            # What the code was made with, not today's files: old code does not pass for new.
            set(mhfu_made_with ${MHF_MHFU_GENERATED}/mhfu_code_version.txt ${MHF_MHFU_GENERATED}/mhfu_symbols.toml)
            foreach(f IN LISTS mhfu_made_with ITEMS ${MHF_MHFU_GENERATED}/mhfu_executable.txt)
                if(NOT EXISTS ${f})
                    message(FATAL_ERROR "${f} is missing: the code there is from an older version, make it again (games/mhfu/tools/prepare.py)")
                endif()
            endforeach()
            mhf_add_game_module(mhfu_module CODE mhfu_generated PROGRAMS mhfu_programs DISC ${mhfu_generated_disc}
                OUTPUT mhfu-${mhfu_generated_disc}.so EXECUTABLE ${MHF_MHFU_GENERATED}/mhfu_executable.txt
                ABI FORMATS ${mhfu_formats} FORMATS_DISC ${mhfu_generated_disc} ${mhfu_made_with})
            # Before the long build of the code, not when the program refuses it.
            mhf_compile_flags(mhfu_code_flags mhfu_generated)
            add_custom_target(mhfu_code_is_current
                COMMAND ${CMAKE_COMMAND} "-DFILES=${MHF_MHFU_GENERATED}/mhfu_code_version.txt|${MHF_MHFU_GENERATED}/mhfu_symbols.toml"
                        "-DSAME_AS=${MHF_CODE_VERSION_DIR}/code_version.txt|${CMAKE_CURRENT_SOURCE_DIR}/regions/${mhfu_generated_disc}/symbols.toml"
                        "-DFLAGS=${mhfu_code_flags}" "-DSAME_FLAGS=${MHF_MODULE_CODE_FLAGS}" -P ${MHF_MODULE_DIR}/checksum.cmake
                COMMENT "Checking that this version made the recompiled code (if not, run games/mhfu/tools/prepare.py again)" VERBATIM)
            add_dependencies(mhfu_code_is_current mhf_code_version)
            add_dependencies(mhfu_generated mhfu_code_is_current)
            add_dependencies(mhfu_module mhfu_code_is_current)
        endif()
    endif()
    mhf_add_game_program(mhfu host/main.cpp host/action_state.cpp ../shared/hunter_state.cpp ../shared/analog_camera.cpp
        ../shared/enhancements.cpp ../shared/fast_start.cpp ../shared/hold_to_gather.cpp host/horn_songs.cpp host/guide.cpp host/gathering.cpp ../shared/gathering_logic.cpp host/gathering_art.cpp
        host/gathering_game_art.cpp ../shared/sharpness_gauge.cpp ../shared/sharpness_logic.cpp host/monster_health.cpp
        host/monster_health_logic.cpp host/logic_rate.cpp host/fight_bot.cpp host/fight_bot_logic.cpp host/look_bot.cpp
        host/loadouts.cpp host/loadout_logic.cpp host/weapon_tree.cpp host/weapon_tree_logic.cpp host/game_ui.cpp
        host/quest_return.cpp host/key_quests.cpp)
    # One program per region; the launcher picks it by the disc (launcher.cpp, game_program_name).
    set(MHF_MHFU_PROGRAM_NAME "mhfu" CACHE STRING "File name of the Freedom Unite program: mhfu (EU), mhfu-us (NA), mhfu-jp (JP) or mhfu-fuc (FUComplete)")
    set_target_properties(mhfu PROPERTIES OUTPUT_NAME ${MHF_MHFU_PROGRAM_NAME})
    # The FUComplete program leaves out what FUComplete's own options replace (host/main.cpp, kFucomplete).
    target_compile_definitions(mhfu PRIVATE MHF_MHFU_FUC=$<STREQUAL:${MHF_MHFU_PROGRAM_NAME},mhfu-fuc>)
    target_include_directories(mhfu PRIVATE ${mhfu_region_dir})
    if(MHF_MHFU_MODULE)
        target_compile_definitions(mhfu PRIVATE MHF_MHFU_MODULE)
        target_sources(mhfu PRIVATE host/module_programs.cpp ${mhfu_region_dir}/mhfu_region_data.hpp)
        # The releases the program plays, each with the checksum its module must have (host/module_programs.cpp).
        set(mhfu_releases "")
        set(mhfu_abi_includes "")
        foreach(disc IN LISTS MHF_MHFU_DISC)
            mhf_module_abi(mhfu DISC ${disc} FORMATS ${mhfu_formats} FORMATS_DISC ${disc} ${MHF_CODE_VERSION_DIR}/code_version.txt
                ${CMAKE_CURRENT_SOURCE_DIR}/regions/${disc}/symbols.toml)
            string(MAKE_C_IDENTIFIER _${disc} suffix)
            string(APPEND mhfu_abi_includes "#include \"module_abi${suffix}.hpp\"\n")
            string(APPEND mhfu_releases " {MHF_MODULE_ABI${suffix}, \"${disc}\", \"\", MHF_MODULE_ABI${suffix}_FORMAT},")
        endforeach()
        file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/mhfu_releases/mhfu_module_releases.hpp
            CONTENT "// Made by CMake.\n#pragma once\n${mhfu_abi_includes}#define MHF_MHFU_RELEASES${mhfu_releases}\n" @ONLY)
        target_include_directories(mhfu PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/mhfu_releases)
    endif()
    target_link_libraries(mhfu PRIVATE ${mhfu_code} mhf_psp_runtime mhf_psp_tools mhf_core mhf_mhfu_data
        mhf_texture_pack mhf_texture_images mhf_psp_achievements)
    mhf_psp_copy_fonts(mhfu)
    if(WIN32)
        target_sources(mhfu PRIVATE ${MHF_WINDOWS_ICON_RC})
    endif()
    if(TARGET mhf_psp_frontend)
        target_link_libraries(mhfu PRIVATE mhf_psp_frontend)
    endif()
    mhf_target_warnings(mhfu)

    if(MHF_BUILD_TESTS)
        # The song matching of host/horn_songs.cpp, which reads this release's region data (hence the generated folder).
        add_executable(test_mhfu_horn_songs tests/test_horn_songs.cpp host/horn_songs.cpp)
        target_include_directories(test_mhfu_horn_songs PRIVATE host ${mhfu_region_dir} ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_mhfu_horn_songs PRIVATE mhf_psp_runtime mhf_core)
        if(MHF_MHFU_MODULE)
            target_sources(test_mhfu_horn_songs PRIVATE ${mhfu_region_dir}/mhfu_region_data.hpp)
        endif()
        mhf_target_warnings(test_mhfu_horn_songs)
        if(MHF_MHFU_MODULE AND mhfu_disc_count GREATER 1)
            foreach(disc IN LISTS MHF_MHFU_DISC)
                add_test(NAME mhfu_horn_songs_${disc} COMMAND test_mhfu_horn_songs ${disc})
            endforeach()
        else()
            add_test(NAME mhfu_horn_songs COMMAND test_mhfu_horn_songs)
        endif()
    endif()
endif()
