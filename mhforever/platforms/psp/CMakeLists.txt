# PSP platform: recompiler tools, HLE runtime, GE renderer and audio (docs/02-architecture.md §1).
# The runtime arrives in phase 1 (docs/10-roadmap.md).

add_library(mhf_psp_tools STATIC
    tools/code_mod.cpp
    tools/data_bin.cpp
    tools/iso9660.cpp
    tools/mod_options.cpp
    tools/modded_archive.cpp
    tools/overlay_extraction.cpp
    tools/param_sfo.cpp
)
target_include_directories(mhf_psp_tools PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tools)
mhf_target_warnings(mhf_psp_tools)

# Function-level recompiler (docs/04-recompiler.md).
add_library(mhf_psp_recomp STATIC
    recomp/analysis.cpp
    recomp/emitter.cpp
    recomp/instruction_emitter.cpp
    recomp/programs.cpp
)
target_include_directories(mhf_psp_recomp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/recomp)
target_link_libraries(mhf_psp_recomp PUBLIC psprecomp_core)
mhf_target_warnings(mhf_psp_recomp)

# Which recompiler made some code: a checksum over its sources and the scripts that run it. mhf_recomp writes it beside the
# code, and a game module made from other code than this version's is refused (docs/24-game-module.md).
# (Of psprecomp what the recompiler uses: test psp_module_files.)
file(GLOB _mhf_code_sources CONFIGURE_DEPENDS recomp/*.cpp recomp/*.hpp)
foreach(f IN ITEMS decoder elf32 guest_memory nid_registry sha256)
    list(APPEND _mhf_code_sources ${PROJECT_SOURCE_DIR}/third_party/psprecomp/src/${f}.cpp
        ${PROJECT_SOURCE_DIR}/third_party/psprecomp/include/psprecomp/${f}.hpp)
endforeach()
foreach(f IN ITEMS codegen_policy common)
    list(APPEND _mhf_code_sources ${PROJECT_SOURCE_DIR}/third_party/psprecomp/include/psprecomp/${f}.hpp)
endforeach()
list(APPEND _mhf_code_sources ${PROJECT_SOURCE_DIR}/games/mhfu/tools/prepare.py ${PROJECT_SOURCE_DIR}/games/mhfu/tools/poison_map.py
    ${PROJECT_SOURCE_DIR}/games/mhfu/tools/extract_overlays.cpp ${PROJECT_SOURCE_DIR}/games/mhfu/hooks.txt
    ${PROJECT_SOURCE_DIR}/games/mhfu/tools/find_poison.cpp ${PROJECT_SOURCE_DIR}/games/mhfu/tools/poison_write.cpp
    ${PROJECT_SOURCE_DIR}/games/mhfu/tools/poison_write.hpp)
foreach(f IN ITEMS data_bin iso9660 overlay_extraction) # what the overlays are read from the image with
    list(APPEND _mhf_code_sources ${CMAKE_CURRENT_SOURCE_DIR}/tools/${f}.cpp ${CMAKE_CURRENT_SOURCE_DIR}/tools/${f}.hpp)
endforeach()
string(REPLACE ";" "|" _mhf_code_list "${_mhf_code_sources}")
set(MHF_CODE_FILES ${_mhf_code_sources} CACHE INTERNAL "")
set(MHF_CODE_VERSION_DIR ${CMAKE_CURRENT_BINARY_DIR}/code_version CACHE INTERNAL "")
add_custom_command(OUTPUT ${MHF_CODE_VERSION_DIR}/code_version.hpp ${MHF_CODE_VERSION_DIR}/code_version.txt
    COMMAND ${CMAKE_COMMAND} -DOUT=${MHF_CODE_VERSION_DIR}/code_version.hpp -DTEXT=${MHF_CODE_VERSION_DIR}/code_version.txt
            -DNAME=MHF_CODE_VERSION "-DFILES=${_mhf_code_list}" -P ${CMAKE_CURRENT_SOURCE_DIR}/module/checksum.cmake
    DEPENDS ${_mhf_code_sources} module/checksum.cmake VERBATIM)
add_custom_target(mhf_code_version DEPENDS ${MHF_CODE_VERSION_DIR}/code_version.hpp ${MHF_CODE_VERSION_DIR}/code_version.txt)

add_executable(mhf_recomp recomp/main.cpp)
add_dependencies(mhf_recomp mhf_code_version)
target_include_directories(mhf_recomp PRIVATE ${MHF_CODE_VERSION_DIR})
target_link_libraries(mhf_recomp PRIVATE mhf_psp_recomp)
mhf_target_warnings(mhf_recomp)

add_subdirectory(runtime)
add_subdirectory(module)
add_subdirectory(direct)

# Frame interpolation's matching (frontend/frame_matching.*) and the part both GPU renderers share
# (frontend/interpolation_replay.*, its helper threads frontend/helper_pool.*): pure, so the tests use them without SDL.
find_package(Threads REQUIRED)
add_library(mhf_psp_interpolation STATIC frontend/frame_matching.cpp frontend/helper_pool.cpp frontend/interpolation_replay.cpp)
target_include_directories(mhf_psp_interpolation PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/frontend ${CMAKE_CURRENT_SOURCE_DIR}/gpu)
target_link_libraries(mhf_psp_interpolation PUBLIC Threads::Threads)
mhf_target_warnings(mhf_psp_interpolation)

# HUD size and widescreen for the game's 2D (frontend/hud_layout.*), shared by the renderers: pure, so the tests use it
# without SDL.
add_library(mhf_hud_layout STATIC frontend/hud_layout.cpp)
target_include_directories(mhf_hud_layout PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
mhf_target_warnings(mhf_hud_layout)

# Texture packs in PPSSPP's format (frontend/texture_pack.*: the ini, keys and lookups; frontend/texture_images.*: the
# images and their loader; core/host/texture_use.*: which images each area needs). The launcher reviews packs with the first; neither needs SDL.
add_library(mhf_texture_pack STATIC frontend/texture_pack.cpp frontend/zip_archive.cpp)
target_include_directories(mhf_texture_pack PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
target_link_libraries(mhf_texture_pack PRIVATE mhf_xxhash mhf_stb_image)
mhf_target_warnings(mhf_texture_pack)
if(NOT ANDROID) # its installer has a way of its own
    add_subdirectory(setup)
endif()
add_library(mhf_texture_images STATIC frontend/texture_images.cpp)
target_include_directories(mhf_texture_images PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
target_include_directories(mhf_texture_images PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/runtime/include ${PROJECT_SOURCE_DIR}/core) # host_threads.hpp and what it includes, headers alone
target_link_libraries(mhf_texture_images PRIVATE mhf_core mhf_texture_pack mhf_basisu mhf_stb_image)
mhf_target_warnings(mhf_texture_images)

# SMAA 1x shader assembly and LUT views (frontend/smaa_shaders.*): pure C++, no SDL/OpenGL dependency.
add_library(mhf_smaa_shaders STATIC frontend/smaa_shaders.cpp)
target_include_directories(mhf_smaa_shaders PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
target_link_libraries(mhf_smaa_shaders PRIVATE mhf_smaa)
mhf_target_warnings(mhf_smaa_shaders)

if(MHF_WITH_SDL OR MHF_HOST_LIBRARY)
    if(MHF_WITH_SDL)
        set(_mhf_frontend_host mhf_core_host)
        set(_mhf_frontend_gl frontend/gl_backend.cpp)
    else()
        # The platform's own host (MHF_HOST_LIBRARY): no SDL window, so no OpenGL; the software renderer draws, or the
        # Vulkan renderer where the host gives it a window (Host::vulkan_window).
        set(_mhf_frontend_host ${MHF_HOST_LIBRARY})
        set(_mhf_frontend_gl)
    endif()
    # The Vulkan renderer (frontend/vk_*, issue #216), next to OpenGL and picked with --renderer vulkan.
    set(_mhf_frontend_vk)
    if(MHF_VULKAN)
        include(${PROJECT_SOURCE_DIR}/cmake/vulkan_headers.cmake)
        if(TARGET mhf_vulkan_headers)
            set(_mhf_frontend_vk frontend/vk_backend.cpp frontend/vk_context.cpp frontend/vk_present.cpp
                frontend/vk_view.cpp frontend/vk_compositor.cpp)
        endif()
    endif()
    add_library(mhf_psp_frontend STATIC frontend/psp_frontend.cpp frontend/session.cpp frontend/shell.cpp frontend/seat_hub.cpp ${_mhf_frontend_gl} frontend/dialog_overlay.cpp frontend/hall_chat.cpp
                frontend/texture_replacer.cpp frontend/hd_text.cpp frontend/shadow_planner.cpp ${_mhf_frontend_vk})
    target_include_directories(mhf_psp_frontend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/frontend
                               PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gpu ${PROJECT_SOURCE_DIR}/core)
    # mhf_overlay is public: psp_frontend.hpp takes the horn's song panel (overlay/song_panel.hpp).
    target_link_libraries(mhf_psp_frontend PUBLIC mhf_psp_runtime mhf_overlay PRIVATE ${_mhf_frontend_host} mhf_core mhf_action_menu mhf_stb_truetype mhf_psp_interpolation mhf_hud_layout
                                                                    mhf_texture_pack mhf_texture_images mhf_smaa_shaders)
    target_compile_definitions(mhf_psp_frontend PUBLIC MHF_HAS_FRONTEND=1)
    if(_mhf_frontend_vk)
        target_link_libraries(mhf_psp_frontend PUBLIC mhf_vulkan_headers)
        target_compile_definitions(mhf_psp_frontend PRIVATE MHF_HAS_VULKAN=1)
    endif()
    if(_mhf_frontend_gl)
        target_compile_definitions(mhf_psp_frontend PRIVATE MHF_HAS_GL_BACKEND=1)
    endif()
    # Keep the capture's build revision current across ordinary commits and branch switches.
    find_package(Git QUIET)
    set(pacing_revision "unknown")
    if(Git_FOUND)
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --verify HEAD
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" OUTPUT_VARIABLE pacing_head
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(pacing_head MATCHES "^[0-9a-f]+$")
            set(pacing_revision "${pacing_head}")
            execute_process(COMMAND "${GIT_EXECUTABLE}" symbolic-ref -q HEAD
                WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" OUTPUT_VARIABLE pacing_ref
                OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            foreach(ref IN ITEMS HEAD packed-refs "${pacing_ref}")
                if(ref STREQUAL "")
                    continue()
                endif()
                execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --git-path "${ref}"
                    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" OUTPUT_VARIABLE pacing_path
                    OUTPUT_STRIP_TRAILING_WHITESPACE)
                get_filename_component(pacing_path "${pacing_path}" ABSOLUTE BASE_DIR "${PROJECT_SOURCE_DIR}")
                if(EXISTS "${pacing_path}")
                    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pacing_path}")
                endif()
            endforeach()
        endif()
    endif()
    set_source_files_properties(frontend/session.cpp PROPERTIES
        COMPILE_DEFINITIONS "MHF_PACING_VERSION=\"${PROJECT_VERSION}\";MHF_PACING_REVISION=\"${pacing_revision}\"")
    mhf_target_warnings(mhf_psp_frontend)
endif()

# RetroAchievements for PSP games (docs/21-retroachievements.md): the PSP's memory and disc hash for core/achievements.
add_library(mhf_psp_achievements STATIC runtime/src/achievements.cpp)
target_link_libraries(mhf_psp_achievements PUBLIC mhf_psp_runtime mhf_achievements PRIVATE mhf_psp_tools mhf_core)
mhf_target_warnings(mhf_psp_achievements)

add_library(mhf_psp INTERFACE)
target_link_libraries(mhf_psp INTERFACE psprecomp_core mhf_core mhf_psp_tools mhf_psp_runtime)

if(MHF_BUILD_TESTS)
    add_executable(test_iso9660 tests/test_iso9660.cpp)
    target_include_directories(test_iso9660 PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_iso9660 PRIVATE mhf_psp_tools)
    mhf_target_warnings(test_iso9660)
    add_test(NAME psp_iso9660 COMMAND test_iso9660)

    add_executable(test_modded_archive tests/test_modded_archive.cpp)
    target_include_directories(test_modded_archive PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_modded_archive PRIVATE mhf_psp_tools)
    mhf_target_warnings(test_modded_archive)
    add_test(NAME psp_modded_archive COMMAND test_modded_archive)

    add_executable(test_hle_io tests/test_hle_io.cpp)
    target_include_directories(test_hle_io PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    target_link_libraries(test_hle_io PRIVATE mhf_psp_runtime mhf_core)
    mhf_target_warnings(test_hle_io)
    add_test(NAME psp_hle_io COMMAND test_hle_io)

    # Freedom Unite's data install answered from the disc image. The second test is for a developer's own disc:
    # -DMHF_TEST_DISC=<image.iso> -DMHF_TEST_EXECUTABLE=<prepared executable>.
    add_executable(test_data_install tests/test_data_install.cpp)
    target_include_directories(test_data_install PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    target_link_libraries(test_data_install PRIVATE mhf_psp_runtime mhf_prx)
    mhf_target_warnings(test_data_install)
    add_test(NAME psp_data_install COMMAND test_data_install)
    set(MHF_TEST_DISC "" CACHE FILEPATH "A disc image of Freedom Unite for the tests that need one (requires_game_data)")
    set(MHF_TEST_EXECUTABLE "" CACHE FILEPATH "The prepared executable of MHF_TEST_DISC")
    if(MHF_TEST_DISC AND MHF_TEST_EXECUTABLE)
        add_test(NAME psp_data_install_disc COMMAND test_data_install)
        set_tests_properties(psp_data_install_disc PROPERTIES LABELS requires_game_data
            ENVIRONMENT "MHF_TEST_DISC=${MHF_TEST_DISC};MHF_TEST_EXECUTABLE=${MHF_TEST_EXECUTABLE}")
    endif()

    # A draw's vertices worked out together are the ones the plain way gives.
    add_executable(test_ge_vertices tests/test_ge_vertices.cpp)
    target_include_directories(test_ge_vertices PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(test_ge_vertices PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_ge_vertices)
    add_test(NAME psp_ge_vertices COMMAND test_ge_vertices)

    # Which overlay answers at an address, when overlays share memory.
    add_executable(test_overlays tests/test_overlays.cpp)
    target_include_directories(test_overlays PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_overlays PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_overlays)
    add_test(NAME psp_overlays COMMAND test_overlays)

    # State kept per runtime, several runtimes side by side.
    add_executable(test_runtime_state tests/test_runtime_state.cpp)
    target_include_directories(test_runtime_state PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_runtime_state PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_runtime_state)
    add_test(NAME psp_runtime_state COMMAND test_runtime_state)

    # Mods that change the game's code: their format, and the functions they change going to the interpreter.
    add_executable(test_code_mods tests/test_code_mods.cpp)
    target_include_directories(test_code_mods PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    target_link_libraries(test_code_mods PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_code_mods)
    add_test(NAME psp_code_mods COMMAND test_code_mods)

    # A non-local return into a long recompiled function.
    add_executable(test_resume tests/test_resume.cpp)
    target_include_directories(test_resume PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_resume PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_resume)
    add_test(NAME psp_resume COMMAND test_resume)

    # The fibers, also with the hand-written switch Android uses where this machine can run it (Linux x86_64 or arm64).
    set(_mhf_fiber_tests test_fiber)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|aarch64)$")
        list(APPEND _mhf_fiber_tests test_fiber_asm)
    endif()
    foreach(_mhf_fiber_test IN LISTS _mhf_fiber_tests)
        add_executable(${_mhf_fiber_test} tests/test_fiber.cpp runtime/src/fiber.cpp)
        target_include_directories(${_mhf_fiber_test} PRIVATE ${PROJECT_SOURCE_DIR}/tests/support
            ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
        target_compile_definitions(${_mhf_fiber_test} PRIVATE MHF_FIBER_TEST_NAME="${_mhf_fiber_test}")
        mhf_target_warnings(${_mhf_fiber_test})
        add_test(NAME psp_${_mhf_fiber_test} COMMAND ${_mhf_fiber_test})
    endforeach()
    if(TARGET test_fiber_asm)
        target_compile_definitions(test_fiber_asm PRIVATE MHF_FIBER_ASM)
    endif()

    add_executable(test_frame_matching tests/test_frame_matching.cpp)
    target_include_directories(test_frame_matching PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_frame_matching PRIVATE mhf_psp_interpolation)
    mhf_target_warnings(test_frame_matching)
    add_test(NAME psp_frame_matching COMMAND test_frame_matching)

    add_executable(test_fire tests/test_fire.cpp)
    target_include_directories(test_fire PRIVATE ${PROJECT_SOURCE_DIR}/tests/support frontend)
    mhf_target_warnings(test_fire)
    add_test(NAME psp_fire COMMAND test_fire)

    add_executable(test_map_tiles tests/test_map_tiles.cpp)
    target_include_directories(test_map_tiles PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    mhf_target_warnings(test_map_tiles)
    add_test(NAME psp_map_tiles COMMAND test_map_tiles)

    add_executable(test_helper_pool tests/test_helper_pool.cpp)
    target_include_directories(test_helper_pool PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_helper_pool PRIVATE mhf_psp_interpolation)
    mhf_target_warnings(test_helper_pool)
    add_test(NAME psp_helper_pool COMMAND test_helper_pool)

    add_executable(test_entry_pool tests/test_entry_pool.cpp)
    target_include_directories(test_entry_pool PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    mhf_target_warnings(test_entry_pool)
    add_test(NAME psp_entry_pool COMMAND test_entry_pool)

    add_executable(test_interpolation_replay tests/test_interpolation_replay.cpp)
    target_include_directories(test_interpolation_replay PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_interpolation_replay PRIVATE mhf_psp_interpolation)
    mhf_target_warnings(test_interpolation_replay)
    add_test(NAME psp_interpolation_replay COMMAND test_interpolation_replay)

    add_executable(test_shadow_load tests/test_shadow_load.cpp)
    target_include_directories(test_shadow_load PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_shadow_load PRIVATE mhf_psp_interpolation)
    mhf_target_warnings(test_shadow_load)
    add_test(NAME psp_shadow_load COMMAND test_shadow_load)

    add_executable(test_frame_pacing_capture tests/test_frame_pacing_capture.cpp)
    target_include_directories(test_frame_pacing_capture PRIVATE frontend ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_frame_pacing_capture)
    add_test(NAME psp_frame_pacing_capture COMMAND test_frame_pacing_capture)
    add_executable(test_fps_counter tests/test_fps_counter.cpp)
    target_include_directories(test_fps_counter PRIVATE frontend ${PROJECT_SOURCE_DIR}/tests/support)
    mhf_target_warnings(test_fps_counter)
    add_test(NAME psp_fps_counter COMMAND test_fps_counter)

    # Split screen's layouts and the slots a renderer hands its pictures to the compositor through (no Vulkan).
    add_executable(test_split_screen tests/test_split_screen.cpp)
    target_include_directories(test_split_screen PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    find_package(Threads REQUIRED)
    target_link_libraries(test_split_screen PRIVATE Threads::Threads)
    mhf_target_warnings(test_split_screen)
    add_test(NAME psp_split_screen COMMAND test_split_screen)

    add_executable(test_shadow_geometry tests/test_shadow_geometry.cpp)
    target_include_directories(test_shadow_geometry PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    mhf_target_warnings(test_shadow_geometry)
    add_test(NAME psp_shadow_geometry COMMAND test_shadow_geometry)

    add_executable(test_mapped_memory tests/test_mapped_memory.cpp)
    target_include_directories(test_mapped_memory PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    mhf_target_warnings(test_mapped_memory)
    add_test(NAME psp_mapped_memory COMMAND test_mapped_memory)
    add_executable(test_picture_rate tests/test_picture_rate.cpp)
    target_include_directories(test_picture_rate PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    mhf_target_warnings(test_picture_rate)
    add_test(NAME psp_picture_rate COMMAND test_picture_rate)

    add_executable(test_texture_pack tests/test_texture_pack.cpp)
    target_include_directories(test_texture_pack PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_texture_pack PRIVATE mhf_texture_pack mhf_texture_images mhf_xxhash)
    mhf_target_warnings(test_texture_pack)
    add_test(NAME psp_texture_pack COMMAND test_texture_pack)
    add_executable(test_texture_use tests/test_texture_use.cpp)
    target_include_directories(test_texture_use PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_texture_use PRIVATE mhf_core mhf_texture_pack mhf_texture_images)
    mhf_target_warnings(test_texture_use)
    add_test(NAME psp_texture_use COMMAND test_texture_use)

    add_executable(test_texture_images tests/test_texture_images.cpp)
    target_include_directories(test_texture_images PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${PROJECT_SOURCE_DIR}/third_party/basisu/zstd)
    target_link_libraries(test_texture_images PRIVATE mhf_texture_images mhf_basisu)
    mhf_target_warnings(test_texture_images)
    add_test(NAME psp_texture_images COMMAND test_texture_images)

    add_executable(test_pipeline_cache_file tests/test_pipeline_cache_file.cpp)
    target_include_directories(test_pipeline_cache_file PRIVATE frontend ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_pipeline_cache_file PRIVATE Threads::Threads)
    mhf_target_warnings(test_pipeline_cache_file)
    add_test(NAME psp_pipeline_cache_file COMMAND test_pipeline_cache_file)

    add_executable(test_texture_filter tests/test_texture_filter.cpp)
    target_include_directories(test_texture_filter PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    mhf_target_warnings(test_texture_filter)
    add_test(NAME psp_texture_filter COMMAND test_texture_filter)

    add_executable(test_sharpness_blade tests/test_sharpness_blade.cpp)
    target_include_directories(test_sharpness_blade PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    mhf_target_warnings(test_sharpness_blade)
    add_test(NAME psp_sharpness_blade COMMAND test_sharpness_blade)

    add_executable(test_smaa tests/test_smaa.cpp)
    target_include_directories(test_smaa PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_smaa PRIVATE mhf_smaa_shaders)
    mhf_target_warnings(test_smaa)
    add_test(NAME psp_smaa COMMAND test_smaa)

    # Every shader of the renderer, also as OpenGL ES (Android) takes it.
    add_executable(test_gl_shaders tests/test_gl_shaders.cpp)
    target_include_directories(test_gl_shaders PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    target_link_libraries(test_gl_shaders PRIVATE mhf_smaa_shaders)
    mhf_target_warnings(test_gl_shaders)
    add_test(NAME psp_gl_shaders COMMAND test_gl_shaders)

    add_executable(test_hud_layout tests/test_hud_layout.cpp)
    target_include_directories(test_hud_layout PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_hud_layout PRIVATE mhf_hud_layout)
    mhf_target_warnings(test_hud_layout)
    add_test(NAME psp_hud_layout COMMAND test_hud_layout)

    if(MHF_WITH_SDL)
        # A player's session of the frontend, headless: driven through a SessionIO of the test's own.
        add_executable(test_session tests/test_session.cpp)
        target_include_directories(test_session PRIVATE gpu runtime/src ${PROJECT_SOURCE_DIR}/core ${PROJECT_SOURCE_DIR}/tests/support)
        target_compile_definitions(test_session PRIVATE MHF_FONT_DIR="${PROJECT_SOURCE_DIR}/third_party/fonts/liberation-sans")
        target_link_libraries(test_session PRIVATE mhf_psp_frontend)
        mhf_target_warnings(test_session)
        add_test(NAME psp_session COMMAND test_session)

        # Split screen's seats: what the main thread takes from the host for each player's session, and back.
        add_executable(test_seat_hub tests/test_seat_hub.cpp)
        target_include_directories(test_seat_hub PRIVATE ${PROJECT_SOURCE_DIR}/core ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_seat_hub PRIVATE mhf_psp_frontend mhf_core)
        mhf_target_warnings(test_seat_hub)
        add_test(NAME psp_seat_hub COMMAND test_seat_hub)

        # The game's own round shadows, and what is drawn from their image and stays.
        add_executable(test_round_shadows tests/test_round_shadows.cpp)
        target_include_directories(test_round_shadows PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_round_shadows PRIVATE mhf_psp_frontend)
        mhf_target_warnings(test_round_shadows)
        add_test(NAME psp_round_shadows COMMAND test_round_shadows)

        add_executable(test_frame_pacing_gl tests/test_frame_pacing_gl.cpp)
        target_include_directories(test_frame_pacing_gl PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_frame_pacing_gl PRIVATE mhf_psp_frontend SDL3::SDL3-static)
        mhf_target_warnings(test_frame_pacing_gl)
        add_test(NAME psp_frame_pacing_gl COMMAND test_frame_pacing_gl)

        add_executable(test_smaa_gl tests/test_smaa_gl.cpp)
        target_include_directories(test_smaa_gl PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_smaa_gl PRIVATE mhf_smaa_shaders SDL3::SDL3-static)
        mhf_target_warnings(test_smaa_gl)
        add_test(NAME psp_smaa_gl COMMAND test_smaa_gl)
        # HD text's pages against a plain drawing of them.
        add_executable(test_hd_text tests/test_hd_text.cpp)
        target_include_directories(test_hd_text PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_hd_text PRIVATE mhf_psp_frontend mhf_texture_images)
        mhf_target_warnings(test_hd_text)
        add_test(NAME psp_hd_text COMMAND test_hd_text)
        # Texture packs and HD text drawn (the same checks as psp_texture_pack_vk for Vulkan).
        add_executable(test_texture_pack_gl tests/test_texture_pack_draw.cpp)
        target_include_directories(test_texture_pack_gl PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_texture_pack_gl PRIVATE mhf_psp_frontend mhf_texture_pack mhf_texture_images SDL3::SDL3-static)
        target_compile_definitions(test_texture_pack_gl PRIVATE MHF_TEST_OPENGL=1)
        mhf_target_warnings(test_texture_pack_gl)
        add_test(NAME psp_texture_pack_gl COMMAND test_texture_pack_gl)
        # Projected shadows drawn (the same checks as psp_shadows_vk for Vulkan).
        add_executable(test_shadows_gl tests/test_shadows_draw.cpp)
        target_include_directories(test_shadows_gl PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_shadows_gl PRIVATE mhf_psp_frontend SDL3::SDL3-static)
        target_compile_definitions(test_shadows_gl PRIVATE MHF_TEST_OPENGL=1)
        mhf_target_warnings(test_shadows_gl)
        add_test(NAME psp_shadows_gl COMMAND test_shadows_gl)
        # The hunting horn's songs over the quest HUD (the same checks as psp_horn_songs_vk for Vulkan).
        add_executable(test_horn_songs_gl tests/test_horn_songs_draw.cpp)
        target_include_directories(test_horn_songs_gl PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_horn_songs_gl PRIVATE mhf_psp_frontend SDL3::SDL3-static)
        target_compile_definitions(test_horn_songs_gl PRIVATE MHF_TEST_OPENGL=1)
        mhf_target_warnings(test_horn_songs_gl)
        add_test(NAME psp_horn_songs_gl COMMAND test_horn_songs_gl)
        set_tests_properties(psp_frame_pacing_gl psp_smaa_gl psp_texture_pack_gl psp_shadows_gl psp_horn_songs_gl PROPERTIES SKIP_RETURN_CODE 77 LABELS opengl)
        if(NOT WIN32)
            set_tests_properties(psp_frame_pacing_gl psp_smaa_gl psp_texture_pack_gl psp_shadows_gl psp_horn_songs_gl PROPERTIES
                ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;ASAN_OPTIONS=detect_leaks=0")
        endif()

        # Every program of the renderer in a real context. On Android it is a program the app starts like a game, on
        # the device's own OpenGL ES driver (cmake/game_program.cmake).
        mhf_add_game_program(test_gl_shaders_gl tests/test_gl_shaders_gl.cpp)
        target_include_directories(test_gl_shaders_gl PRIVATE ${PROJECT_SOURCE_DIR}/tests/support frontend)
        target_link_libraries(test_gl_shaders_gl PRIVATE mhf_smaa_shaders)
        if(NOT ANDROID)
            target_link_libraries(test_gl_shaders_gl PRIVATE SDL3::SDL3-static)
            add_test(NAME psp_gl_shaders_gl COMMAND test_gl_shaders_gl)
            set_tests_properties(psp_gl_shaders_gl PROPERTIES SKIP_RETURN_CODE 77 LABELS opengl)
            if(NOT WIN32)
                set_tests_properties(psp_gl_shaders_gl PROPERTIES
                    ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;ASAN_OPTIONS=detect_leaks=0")
            endif()
        endif()
        mhf_target_warnings(test_gl_shaders_gl)

        # The Vulkan renderer's window: a picture shown through the swapchain and read back (lavapipe in CI).
        if(_mhf_frontend_vk)
            add_executable(test_vk_present tests/test_vk_present.cpp)
            target_include_directories(test_vk_present PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_vk_present PRIVATE mhf_psp_frontend mhf_core_host)
            mhf_target_warnings(test_vk_present)
            add_test(NAME psp_vk_present COMMAND test_vk_present)
            # HDR10 (--hdr): the colours against known values, the swapchain's format, and the pass that converts the picture.
            add_executable(test_hdr_vk tests/test_hdr_vk.cpp)
            target_include_directories(test_hdr_vk PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_hdr_vk PRIVATE mhf_psp_frontend mhf_core_host)
            mhf_target_warnings(test_hdr_vk)
            add_test(NAME psp_hdr_vk COMMAND test_hdr_vk)
            # The renderer's flips and the frame pacing measurement, as psp_frame_pacing_gl for OpenGL.
            add_executable(test_frame_pacing_vk tests/test_frame_pacing_vk.cpp)
            target_include_directories(test_frame_pacing_vk PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_frame_pacing_vk PRIVATE mhf_psp_frontend mhf_core_host)
            mhf_target_warnings(test_frame_pacing_vk)
            add_test(NAME psp_frame_pacing_vk COMMAND test_frame_pacing_vk)
            # Widescreen and the HUD size: the 2D placed as the OpenGL renderer places it, the picture at the window's shape
            # (and at a split-screen view's, with frame interpolation).
            add_executable(test_widescreen_vk tests/test_widescreen_vk.cpp)
            target_include_directories(test_widescreen_vk PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_widescreen_vk PRIVATE mhf_psp_frontend mhf_core_host)
            mhf_target_warnings(test_widescreen_vk)
            add_test(NAME psp_widescreen_vk COMMAND test_widescreen_vk)
            # SMAA (in the flip's pictures and those in between) and the in-game menu's blurred background.
            add_executable(test_post_vk tests/test_post_vk.cpp)
            target_include_directories(test_post_vk PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_post_vk PRIVATE mhf_psp_frontend mhf_core_host)
            mhf_target_warnings(test_post_vk)
            add_test(NAME psp_post_vk COMMAND test_post_vk)
            # Texture packs and HD text: a made-up pack's image in place of a made-up texture, as psp_texture_pack_gl.
            add_executable(test_texture_pack_vk tests/test_texture_pack_draw.cpp)
            target_include_directories(test_texture_pack_vk PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_texture_pack_vk PRIVATE mhf_psp_frontend mhf_core_host mhf_texture_pack mhf_texture_images)
            mhf_target_warnings(test_texture_pack_vk)
            add_test(NAME psp_texture_pack_vk COMMAND test_texture_pack_vk)
            add_executable(test_shadows_vk tests/test_shadows_draw.cpp)
            target_include_directories(test_shadows_vk PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_shadows_vk PRIVATE mhf_psp_frontend mhf_core_host)
            mhf_target_warnings(test_shadows_vk)
            add_test(NAME psp_shadows_vk COMMAND test_shadows_vk)
            # The hunting horn's songs over the quest HUD, in a split-screen player's view, as psp_horn_songs_gl.
            add_executable(test_horn_songs_vk tests/test_horn_songs_draw.cpp)
            target_include_directories(test_horn_songs_vk PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_horn_songs_vk PRIVATE mhf_psp_frontend mhf_core_host)
            mhf_target_warnings(test_horn_songs_vk)
            add_test(NAME psp_horn_songs_vk COMMAND test_horn_songs_vk)
            # The internal resolution changed while playing, also without memory for it, and a copy past a target's edge.
            add_executable(test_vk_scale tests/test_vk_scale.cpp)
            target_include_directories(test_vk_scale PRIVATE gpu ${PROJECT_SOURCE_DIR}/tests/support)
            target_link_libraries(test_vk_scale PRIVATE mhf_psp_frontend mhf_core_host)
            mhf_target_warnings(test_vk_scale)
            set(_mhf_vk_scale_dump ${CMAKE_CURRENT_BINARY_DIR}/vk_scale_dump)
            add_test(NAME psp_vk_scale COMMAND test_vk_scale ${_mhf_vk_scale_dump})
            set(_mhf_vk_scale_env "MHF_VK_DUMP=${_mhf_vk_scale_dump}" MHF_VK_DUMP_EVERY=1)
            if(NOT WIN32)
                list(APPEND _mhf_vk_scale_env SDL_VIDEO_DRIVER=offscreen ASAN_OPTIONS=detect_leaks=0)
            endif()
            set_tests_properties(psp_vk_scale PROPERTIES SKIP_RETURN_CODE 77 LABELS vulkan ENVIRONMENT "${_mhf_vk_scale_env}")
            # Shadows on at the start: their pipelines are not left for the first picture with them. Only the first renderer's
            # are turned on later.
            set_tests_properties(psp_shadows_vk PROPERTIES FAIL_REGULAR_EXPRESSION "made during play.*made during play")
            set_tests_properties(psp_vk_present psp_hdr_vk psp_frame_pacing_vk psp_widescreen_vk psp_post_vk psp_texture_pack_vk psp_shadows_vk psp_horn_songs_vk PROPERTIES SKIP_RETURN_CODE 77 LABELS vulkan)
            if(NOT WIN32)
                set_tests_properties(psp_vk_present psp_hdr_vk psp_frame_pacing_vk psp_widescreen_vk psp_post_vk psp_texture_pack_vk psp_shadows_vk psp_horn_songs_vk PROPERTIES
                    ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;ASAN_OPTIONS=detect_leaks=0")
            endif()
        endif()
    endif()

    # The Vulkan renderer's SPIR-V (frontend/vk_shaders.inc) is made from the GLSL sources next to it.
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME psp_vk_shaders COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/frontend/vk_shaders/generate.py --check)
    endif()

    find_program(MHF_GLSLANG_VALIDATOR NAMES glslangValidator)
    if(MHF_GLSLANG_VALIDATOR)
        add_test(NAME psp_smaa_glslang
                 COMMAND ${CMAKE_COMMAND}
                     -DTEST_SMAA=$<TARGET_FILE:test_smaa>
                     -DGLSLANG=${MHF_GLSLANG_VALIDATOR}
                     -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/smaa_glslang_check
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_smaa_glslang.cmake)
        add_test(NAME psp_gl_shaders_glslang
                 COMMAND ${CMAKE_COMMAND}
                     -DTEST_GL_SHADERS=$<TARGET_FILE:test_gl_shaders>
                     -DGLSLANG=${MHF_GLSLANG_VALIDATOR}
                     -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/gl_shaders_glslang_check
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_gl_shaders_glslang.cmake)
    endif()

    add_executable(test_hall_chat tests/test_hall_chat.cpp frontend/hall_chat.cpp)
    target_include_directories(test_hall_chat PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    target_link_libraries(test_hall_chat PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_hall_chat)
    add_test(NAME psp_hall_chat COMMAND test_hall_chat)

    add_executable(test_adhocctl tests/test_adhocctl.cpp)
    target_include_directories(test_adhocctl PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    target_link_libraries(test_adhocctl PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_adhocctl)
    add_test(NAME psp_adhocctl COMMAND test_adhocctl)

    add_executable(test_adhocctl_backpressure tests/test_adhocctl_backpressure.cpp runtime/src/adhoc_link_aemu.cpp runtime/src/dns_lookup.cpp)
    target_include_directories(test_adhocctl_backpressure PRIVATE
        ${PROJECT_SOURCE_DIR}/tests/support
        ${PROJECT_SOURCE_DIR}/third_party/aemu_postoffice/adhocctl/client
        ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    if(WIN32)
        target_link_libraries(test_adhocctl_backpressure PRIVATE ws2_32)
    endif()
    mhf_target_warnings(test_adhocctl_backpressure)
    add_test(NAME psp_adhocctl_backpressure COMMAND test_adhocctl_backpressure)

    add_executable(test_dns_lookup tests/test_dns_lookup.cpp runtime/src/dns_lookup.cpp)
    target_include_directories(test_dns_lookup PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    if(WIN32)
        target_link_libraries(test_dns_lookup PRIVATE ws2_32)
    endif()
    mhf_target_warnings(test_dns_lookup)
    add_test(NAME psp_dns_lookup COMMAND test_dns_lookup)

    if(NOT WIN32)
        add_executable(test_adhoc_damaged tests/test_adhoc_damaged.cpp)
        target_include_directories(test_adhoc_damaged PRIVATE ${PROJECT_SOURCE_DIR}/tests/support runtime/src)
        target_link_libraries(test_adhoc_damaged PRIVATE mhf_psp_runtime)
        mhf_target_warnings(test_adhoc_damaged)
        add_test(NAME psp_adhoc_damaged COMMAND test_adhoc_damaged)
        set_tests_properties(psp_adhoc_damaged PROPERTIES TIMEOUT 60)
    endif()

    add_executable(test_network_probe tests/test_network_probe.cpp)
    target_include_directories(test_network_probe PRIVATE ${PROJECT_SOURCE_DIR}/tests/support runtime/src)
    mhf_target_warnings(test_network_probe)
    add_test(NAME psp_network_probe COMMAND test_network_probe)

    add_executable(test_host_pause tests/test_host_pause.cpp)
    target_include_directories(test_host_pause PRIVATE ${PROJECT_SOURCE_DIR}/tests/support runtime/src)
    target_link_libraries(test_host_pause PRIVATE mhf_psp_runtime mhf_core)
    mhf_target_warnings(test_host_pause)
    add_test(NAME psp_host_pause COMMAND test_host_pause)
    set_tests_properties(psp_host_pause PROPERTIES TIMEOUT 15)

    add_executable(test_network_timeouts tests/test_network_timeouts.cpp)
    target_include_directories(test_network_timeouts PRIVATE ${PROJECT_SOURCE_DIR}/tests/support runtime/src)
    target_link_libraries(test_network_timeouts PRIVATE mhf_psp_runtime mhf_core)
    mhf_target_warnings(test_network_timeouts)
    add_test(NAME psp_network_timeouts COMMAND test_network_timeouts)
    add_test(NAME psp_network_timeouts_diagnostics COMMAND test_network_timeouts)
    set_tests_properties(psp_network_timeouts PROPERTIES ENVIRONMENT "MHF_NET_DIAGNOSTICS=0" TIMEOUT 15)
    set_tests_properties(psp_network_timeouts_diagnostics PROPERTIES ENVIRONMENT "MHF_NET_DIAGNOSTICS=1" TIMEOUT 15)

    # Several consoles in one program, on a local network instead of a server (split screen).
    add_executable(test_adhoc_local tests/test_adhoc_local.cpp)
    target_include_directories(test_adhoc_local PRIVATE ${PROJECT_SOURCE_DIR}/tests/support runtime/src)
    target_link_libraries(test_adhoc_local PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_adhoc_local)
    add_test(NAME psp_adhoc_local COMMAND test_adhoc_local)
    set_tests_properties(psp_adhoc_local PROPERTIES TIMEOUT 60)

    # Against a real ad hoc server; skipped unless MHF_ADHOC_TEST_SERVER names one.
    add_executable(test_adhocctl_server tests/test_adhocctl_server.cpp)
    target_include_directories(test_adhocctl_server PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    target_link_libraries(test_adhocctl_server PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_adhocctl_server)
    add_test(NAME psp_adhocctl_server COMMAND test_adhocctl_server)
    set_tests_properties(psp_adhocctl_server PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(test_save_crypto tests/test_save_crypto.cpp)
    target_include_directories(test_save_crypto PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_save_crypto PRIVATE mhf_save_crypto)
    mhf_target_warnings(test_save_crypto)
    add_test(NAME psp_save_crypto COMMAND test_save_crypto)

    add_executable(test_hle_savedata tests/test_hle_savedata.cpp)
    target_include_directories(test_hle_savedata PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    target_link_libraries(test_hle_savedata PRIVATE mhf_psp_runtime mhf_save_crypto mhf_core)
    mhf_target_warnings(test_hle_savedata)
    add_test(NAME psp_hle_savedata COMMAND test_hle_savedata)

    add_executable(test_name_keyboard tests/test_name_keyboard.cpp)
    target_include_directories(test_name_keyboard PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_name_keyboard PRIVATE mhf_psp_runtime mhf_core)
    mhf_target_warnings(test_name_keyboard)
    add_test(NAME psp_name_keyboard COMMAND test_name_keyboard)

    add_executable(test_audio_mix tests/test_audio_mix.cpp)
    target_include_directories(test_audio_mix PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    target_link_libraries(test_audio_mix PRIVATE mhf_psp_runtime mhf_core)
    mhf_target_warnings(test_audio_mix)
    add_test(NAME psp_audio_mix COMMAND test_audio_mix)
    add_executable(test_late_flips tests/test_late_flips.cpp)
    target_include_directories(test_late_flips PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_late_flips PRIVATE mhf_psp_runtime mhf_core)
    mhf_target_warnings(test_late_flips)
    add_test(NAME psp_late_flips COMMAND test_late_flips)

    add_executable(test_host_sha1 tests/test_host_sha1.cpp)
    target_include_directories(test_host_sha1 PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_host_sha1 PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_host_sha1)
    add_test(NAME psp_host_sha1 COMMAND test_host_sha1)

    add_executable(test_shared_music tests/test_shared_music.cpp)
    target_include_directories(test_shared_music PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/runtime/src)
    target_link_libraries(test_shared_music PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_shared_music)
    add_test(NAME psp_shared_music COMMAND test_shared_music)

    add_executable(test_shadow_pairs tests/test_shadow_pairs.cpp)
    target_include_directories(test_shadow_pairs PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    mhf_target_warnings(test_shadow_pairs)
    add_test(NAME psp_shadow_pairs COMMAND test_shadow_pairs)

    add_executable(test_shadow_figures tests/test_shadow_figures.cpp)
    target_include_directories(test_shadow_figures PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/frontend)
    mhf_target_warnings(test_shadow_figures)
    add_test(NAME psp_shadow_figures COMMAND test_shadow_figures)

    add_executable(test_sas_shared tests/test_sas_shared.cpp)
    target_include_directories(test_sas_shared PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_sas_shared PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_sas_shared)
    add_test(NAME psp_sas_shared COMMAND test_sas_shared)

    add_executable(test_recomp_analysis tests/test_recomp_analysis.cpp)
    target_include_directories(test_recomp_analysis PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_recomp_analysis PRIVATE mhf_psp_recomp)
    mhf_target_warnings(test_recomp_analysis)
    add_test(NAME psp_recomp_analysis COMMAND test_recomp_analysis)

    add_executable(test_region_data tests/test_region_data.cpp)
    target_include_directories(test_region_data PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_region_data PRIVATE mhf_psp_recomp)
    mhf_target_warnings(test_region_data)
    add_test(NAME psp_region_data COMMAND test_region_data)

    # The entries of a program that plays several releases; each run is a process of its own, as the release is chosen once.
    add_executable(test_region_choice tests/test_region_choice.cpp)
    target_include_directories(test_region_choice PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_region_choice PRIVATE mhf_psp_runtime)
    mhf_target_warnings(test_region_choice)
    foreach(run first second unchosen)
        add_test(NAME psp_region_choice_${run} COMMAND test_region_choice ${run})
    endforeach()
endif()
