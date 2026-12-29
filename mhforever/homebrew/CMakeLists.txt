# Our own PSP test programs (docs/10-roadmap.md phase 1). They are built with the pspdev toolchain when it is
# available (PSPDEV environment variable or /opt/pspdev), recompiled with mhf_recomp and run natively as tests.

set(MHF_PSPDEV "$ENV{PSPDEV}" CACHE PATH "pspdev toolchain root")
if(NOT MHF_PSPDEV AND EXISTS /opt/pspdev/bin/psp-gcc)
    set(MHF_PSPDEV /opt/pspdev CACHE PATH "pspdev toolchain root" FORCE)
endif()
if(NOT MHF_PSPDEV OR NOT EXISTS ${MHF_PSPDEV}/bin/psp-gcc${CMAKE_EXECUTABLE_SUFFIX})
    message(STATUS "pspdev not found: homebrew tests disabled")
    return()
endif()
find_program(MHF_MAKE NAMES make gmake REQUIRED)

# mhf_add_homebrew(<name> EXPECT <regex>)
function(mhf_add_homebrew name)
    cmake_parse_arguments(ARG "" "EXPECT" "" ${ARGN})
    set(src ${CMAKE_CURRENT_SOURCE_DIR}/${name})
    set(work ${CMAKE_CURRENT_BINARY_DIR}/${name}_psp)
    file(GLOB inputs CONFIGURE_DEPENDS ${src}/*)
    add_custom_command(
        OUTPUT ${work}/${name}.elf
        COMMAND ${CMAKE_COMMAND} -E make_directory ${work}
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${src} ${work}
        COMMAND ${CMAKE_COMMAND} -E env PATH=${MHF_PSPDEV}/bin:$ENV{PATH} PSPDEV=${MHF_PSPDEV}
                PSPSDK=${MHF_PSPDEV}/psp/sdk ${MHF_MAKE} -C ${work} --no-print-directory
        DEPENDS ${inputs}
        COMMENT "Building homebrew ${name} with pspdev"
        VERBATIM)
    add_custom_target(${name}_elf DEPENDS ${work}/${name}.elf)
    mhf_add_recompiled_program(hb_${name} ELF ${work}/${name}.elf PARTS 2)
    add_dependencies(hb_${name} ${name}_elf)
    add_test(NAME homebrew_${name} COMMAND hb_${name} ${work}/${name}.elf --memstick ${work}/memstick)
    # Every run of a program shares its memory stick folder: never at the same time (ctest -j).
    set_tests_properties(homebrew_${name} PROPERTIES PASS_REGULAR_EXPRESSION "${ARG_EXPECT}" TIMEOUT 60
                         RESOURCE_LOCK ${work}/memstick)
    # Same program run entirely by the fallback interpreter, so interpreter and recompiler stay in agreement.
    add_test(NAME homebrew_${name}_interpreted COMMAND hb_${name} ${work}/${name}.elf --memstick ${work}/memstick)
    set_tests_properties(homebrew_${name}_interpreted PROPERTIES PASS_REGULAR_EXPRESSION "${ARG_EXPECT}" TIMEOUT 60
                         ENVIRONMENT "MHF_INTERPRET_ONLY=1" RESOURCE_LOCK ${work}/memstick)
    # And as direct code (docs/25-direct-code.md), translated by the program that runs it.
    if(TARGET mhf_direct_homebrew)
        add_test(NAME homebrew_${name}_direct COMMAND mhf_direct_homebrew ${work}/${name}.elf --memstick ${work}/memstick)
        set_tests_properties(homebrew_${name}_direct PROPERTIES PASS_REGULAR_EXPRESSION "${ARG_EXPECT}" TIMEOUT 60
                             RESOURCE_LOCK ${work}/memstick)
    endif()
endfunction()

mhf_add_homebrew(hello EXPECT "hello from the PSP runtime\ncount 1\ncount 2\ncount 3")
mhf_add_homebrew(cputest EXPECT "cputest: [0-9]+ passed, 0 failed")
mhf_add_homebrew(threadtest EXPECT "threadtest: [0-9]+ passed, 0 failed")
mhf_add_homebrew(getest EXPECT "getest: [0-9]+ passed, 0 failed")
mhf_add_homebrew(vfputest EXPECT "vfputest: [0-9]+ passed, 0 failed")
mhf_add_homebrew(savetest EXPECT "savetest: [0-9]+ passed, 0 failed")
mhf_add_homebrew(fonttest EXPECT "fonttest: [0-9]+ passed, 0 failed")
mhf_add_homebrew(motiontest EXPECT "motiontest: done")
mhf_add_homebrew(motiontest3d EXPECT "motiontest3d: done")

# Several runtimes in one process (split screen): the program alone, then twice at once on threads of their own, each
# with what the program gives alone. Threads and their waits, the GE worker, fonts, files and the savedata dialog.
function(mhf_add_homebrew_multi name)
    cmake_parse_arguments(ARG "" "EXPECT" "" ${ARGN})
    set(work ${CMAKE_CURRENT_BINARY_DIR}/${name}_psp)
    mhf_add_recompiled_program(hb_multi_${name} ELF ${work}/${name}.elf PARTS 2
                               MAIN ${PROJECT_SOURCE_DIR}/platforms/psp/runtime/host/homebrew_multi_main.cpp)
    add_dependencies(hb_multi_${name} ${name}_elf)
    add_test(NAME homebrew_${name}_multi
             COMMAND hb_multi_${name} ${work}/${name}.elf --memstick ${work}/memstick-multi --instances 2)
    set_tests_properties(homebrew_${name}_multi PROPERTIES
                         PASS_REGULAR_EXPRESSION "${ARG_EXPECT}.*multi: 2 runtimes at once, each as one alone" TIMEOUT 120
                         RESOURCE_LOCK ${work}/memstick-multi)
endfunction()

mhf_add_homebrew_multi(threadtest EXPECT "threadtest: [0-9]+ passed, 0 failed")
mhf_add_homebrew_multi(getest EXPECT "getest: [0-9]+ passed, 0 failed")
mhf_add_homebrew_multi(fonttest EXPECT "fonttest: [0-9]+ passed, 0 failed")
mhf_add_homebrew_multi(savetest EXPECT "savetest: [0-9]+ passed, 0 failed")

# The GE test once more through the OpenGL renderer (offscreen, results read back into VRAM), when a frontend exists.
if(TARGET mhf_psp_frontend)
    set(work ${CMAKE_CURRENT_BINARY_DIR}/getest_psp)
    add_test(NAME homebrew_getest_opengl COMMAND hb_getest ${work}/getest.elf --memstick ${work}/memstick --window)
    set_tests_properties(homebrew_getest_opengl PROPERTIES PASS_REGULAR_EXPRESSION "getest: [0-9]+ passed, 0 failed"
                         TIMEOUT 60 LABELS opengl ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;MHF_GL_READBACK=1"
                         RESOURCE_LOCK ${work}/memstick)
    # Without the read back: the pixels checked come from the copy of the picture shown and from block transfers.
    add_test(NAME homebrew_getest_opengl_screen COMMAND hb_getest ${work}/getest.elf --memstick ${work}/memstick --window)
    set_tests_properties(homebrew_getest_opengl_screen PROPERTIES PASS_REGULAR_EXPRESSION "getest: [0-9]+ passed, 0 failed"
                         TIMEOUT 60 LABELS opengl ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen"
                         RESOURCE_LOCK ${work}/memstick)
endif()

# The Vulkan renderer (issue #216; lavapipe in CI): the GE test through it, its targets read back into VRAM (skipped where
# there is no Vulkan), and three times where Vulkan cannot start, which must fall back to OpenGL: without a loader and
# with a loader that finds no driver (SDL makes no window for Vulkan), and with no such device (the window made for
# Vulkan is made again for OpenGL).
if(TARGET mhf_psp_frontend AND TARGET mhf_vulkan_headers)
    set(work ${CMAKE_CURRENT_BINARY_DIR}/getest_psp)
    add_test(NAME homebrew_getest_vulkan
             COMMAND hb_getest ${work}/getest.elf --memstick ${work}/memstick --window --renderer vulkan)
    set_tests_properties(homebrew_getest_vulkan PROPERTIES PASS_REGULAR_EXPRESSION "getest: [0-9]+ passed, 0 failed"
                         SKIP_REGULAR_EXPRESSION "no Vulkan: using OpenGL" FAIL_REGULAR_EXPRESSION "Vulkan device was lost"
                         TIMEOUT 60 LABELS vulkan
                         ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;MHF_VK_READBACK=1;ASAN_OPTIONS=detect_leaks=0"
                         RESOURCE_LOCK ${work}/memstick)
    # Without the read back, as a game runs: the pixels checked come from the copy of the picture shown and from block
    # transfers out of the render targets.
    add_test(NAME homebrew_getest_vulkan_screen
             COMMAND hb_getest ${work}/getest.elf --memstick ${work}/memstick --window --renderer vulkan)
    set_tests_properties(homebrew_getest_vulkan_screen PROPERTIES PASS_REGULAR_EXPRESSION "getest: [0-9]+ passed, 0 failed"
                         SKIP_REGULAR_EXPRESSION "no Vulkan: using OpenGL" FAIL_REGULAR_EXPRESSION "Vulkan device was lost"
                         TIMEOUT 60 LABELS vulkan ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;ASAN_OPTIONS=detect_leaks=0"
                         RESOURCE_LOCK ${work}/memstick)
    add_test(NAME homebrew_getest_vulkan_fallback
             COMMAND hb_getest ${work}/getest.elf --memstick ${work}/memstick --window --renderer vulkan)
    set_tests_properties(homebrew_getest_vulkan_fallback PROPERTIES
                         PASS_REGULAR_EXPRESSION "no Vulkan: using OpenGL.*getest: [0-9]+ passed, 0 failed"
                         TIMEOUT 60 LABELS "vulkan;opengl"
                         ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;MHF_GL_READBACK=1;SDL_VULKAN_LIBRARY=mhf-no-such-vulkan-loader"
                         RESOURCE_LOCK ${work}/memstick)
    add_test(NAME homebrew_getest_vulkan_no_driver
             COMMAND hb_getest ${work}/getest.elf --memstick ${work}/memstick --window --renderer vulkan)
    set_tests_properties(homebrew_getest_vulkan_no_driver PROPERTIES
                         PASS_REGULAR_EXPRESSION "no Vulkan: using OpenGL.*getest: [0-9]+ passed, 0 failed"
                         TIMEOUT 60 LABELS "vulkan;opengl"
                         ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;MHF_GL_READBACK=1;VK_ICD_FILENAMES=mhf-no-such-driver.json;VK_DRIVER_FILES=mhf-no-such-driver.json"
                         RESOURCE_LOCK ${work}/memstick)
    add_test(NAME homebrew_getest_vulkan_no_device
             COMMAND hb_getest ${work}/getest.elf --memstick ${work}/memstick --window --renderer vulkan)
    set_tests_properties(homebrew_getest_vulkan_no_device PROPERTIES
                         PASS_REGULAR_EXPRESSION "no Vulkan: using OpenGL.*getest: [0-9]+ passed, 0 failed"
                         TIMEOUT 60 LABELS "vulkan;opengl"
                         ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;MHF_GL_READBACK=1;MHF_VULKAN_DEVICE=99;ASAN_OPTIONS=detect_leaks=0"
                         RESOURCE_LOCK ${work}/memstick)
    # Split screen's pictures: a program alone into the window, then 2 and 4 runtimes at once on one Vulkan device, each
    # renderer into a picture of its own, put together by the compositor; every picture checked against the lone run's.
    # The GE test (its results read back) and motiontest (moving shapes, its last picture compared).
    foreach(program IN ITEMS getest motiontest)
        set(pwork ${CMAKE_CURRENT_BINARY_DIR}/${program}_psp)
        mhf_add_recompiled_program(hb_split_${program} ELF ${pwork}/${program}.elf PARTS 2
                                   MAIN ${PROJECT_SOURCE_DIR}/platforms/psp/runtime/host/homebrew_split_main.cpp)
        add_dependencies(hb_split_${program} ${program}_elf)
        target_link_libraries(hb_split_${program} PRIVATE mhf_core_host)
        target_include_directories(hb_split_${program} PRIVATE ${PROJECT_SOURCE_DIR}/platforms/psp/gpu)
        if(program STREQUAL "getest")
            set(expect "getest: [0-9]+ passed, 0 failed")
            set(flag)
        else()
            set(expect "motiontest: done")
            set(flag --shows-picture)
        endif()
        foreach(n IN ITEMS 2 4)
            add_test(NAME homebrew_${program}_split${n}
                     COMMAND hb_split_${program} ${pwork}/${program}.elf --memstick ${pwork}/memstick-split${n} --instances ${n} ${flag})
            set_tests_properties(homebrew_${program}_split${n} PROPERTIES
                                 PASS_REGULAR_EXPRESSION "${expect}.*split: ${n} runtimes at once on one Vulkan device"
                                 FAIL_REGULAR_EXPRESSION "check\\(s\\) failed;Vulkan device was lost"
                                 SKIP_RETURN_CODE 77 TIMEOUT 180 LABELS vulkan
                                 ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;MHF_VK_READBACK=1;ASAN_OPTIONS=detect_leaks=0"
                                 RESOURCE_LOCK ${pwork}/memstick-split${n})
        endforeach()
    endforeach()
endif()

# Split screen through the frontend, as a game's main plays it (Frontend::open_players, run_players): motiontest played
# by 1 (exactly the one-player path), 2 and 4 players at once, each session through its seat, composed into the window;
# then 4 players ten times in a row, which must start and end every time. SDL's host, whose virtual controllers join.
# The checks of the sound (each game's ring mixed in real time, little missing or dropped) need the games to keep real
# time, so these run alone (RUN_SERIAL): next to other tests on a busy machine they would fall behind and starve.
if(TARGET mhf_psp_frontend AND TARGET mhf_vulkan_headers AND TARGET SDL3::SDL3-static)
    set(pwork ${CMAKE_CURRENT_BINARY_DIR}/motiontest_psp)
    mhf_add_recompiled_program(hb_players_motiontest ELF ${pwork}/motiontest.elf PARTS 2
                               MAIN ${PROJECT_SOURCE_DIR}/platforms/psp/runtime/host/homebrew_players_main.cpp)
    add_dependencies(hb_players_motiontest motiontest_elf)
    target_include_directories(hb_players_motiontest PRIVATE ${PROJECT_SOURCE_DIR}/core ${PROJECT_SOURCE_DIR}/platforms/psp/gpu)
    target_link_libraries(hb_players_motiontest PRIVATE SDL3::SDL3-static) # --join: SDL's virtual controllers
    foreach(n IN ITEMS 1 2 4)
        add_test(NAME homebrew_motiontest_players${n}
                 COMMAND hb_players_motiontest ${pwork}/motiontest.elf --memstick ${pwork}/memstick-players${n}
                         --players ${n} --shows-picture)
        set_tests_properties(homebrew_motiontest_players${n} PROPERTIES
                             PASS_REGULAR_EXPRESSION "motiontest: done.*players: ${n} player\\(s\\), 1 round"
                             FAIL_REGULAR_EXPRESSION "check\\(s\\) failed;Vulkan device was lost"
                             SKIP_REGULAR_EXPRESSION "no Vulkan: using OpenGL"
                             SKIP_RETURN_CODE 77 TIMEOUT 180 LABELS vulkan
                             ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;ASAN_OPTIONS=detect_leaks=0"
                             RESOURCE_LOCK ${pwork}/memstick-players${n} RUN_SERIAL ON)
    endforeach()
    # Players joining (--join): player 2's game starts when its controller presses Cross, players 3 and 4 never join.
    add_test(NAME homebrew_motiontest_players4_join
             COMMAND hb_players_motiontest ${pwork}/motiontest.elf --memstick ${pwork}/memstick-players4j --players 4 --join)
    set_tests_properties(homebrew_motiontest_players4_join PROPERTIES
                         PASS_REGULAR_EXPRESSION "motiontest: done.*players: 4 player\\(s\\), 1 round"
                         FAIL_REGULAR_EXPRESSION "check\\(s\\) failed;Vulkan device was lost"
                         SKIP_REGULAR_EXPRESSION "no Vulkan: using OpenGL"
                         SKIP_RETURN_CODE 77 TIMEOUT 180 LABELS vulkan
                         ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1;ASAN_OPTIONS=detect_leaks=0"
                         RESOURCE_LOCK ${pwork}/memstick-players4j RUN_SERIAL ON)
    # Players joining and leaving while playing (--drop-in): the layout from 1 to 4 players and back, a seat joined again,
    # the end while one player leaves and another joins; then ten rounds of it, which must never hang.
    foreach(rounds IN ITEMS 1 10)
        set(name homebrew_motiontest_drop_in)
        if(rounds GREATER 1)
            set(name homebrew_motiontest_drop_in_rounds)
        endif()
        add_test(NAME ${name}
                 COMMAND hb_players_motiontest ${pwork}/motiontest.elf --memstick ${pwork}/memstick-${name} --drop-in --rounds ${rounds})
        set_tests_properties(${name} PROPERTIES
                             PASS_REGULAR_EXPRESSION "drop-in: ${rounds} round\\(s\\), players joined and left"
                             FAIL_REGULAR_EXPRESSION "check\\(s\\) failed;Vulkan device was lost;FAILED"
                             SKIP_REGULAR_EXPRESSION "no Vulkan: using OpenGL"
                             SKIP_RETURN_CODE 77 TIMEOUT 900 LABELS vulkan
                             ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1;ASAN_OPTIONS=detect_leaks=0"
                             RESOURCE_LOCK ${pwork}/memstick-${name})
    endforeach()
    # The same at a display's rate, as on a console: the compositor keeps it and tells what every view showed.
    add_test(NAME homebrew_motiontest_drop_in_paced
             COMMAND hb_players_motiontest ${pwork}/motiontest.elf --memstick ${pwork}/memstick-paced --drop-in --rounds 1)
    set_tests_properties(homebrew_motiontest_drop_in_paced PROPERTIES
                         PASS_REGULAR_EXPRESSION "\\[pictures\\].*view 1: .* different a second.*drop-in: 1 round\\(s\\), players joined and left"
                         FAIL_REGULAR_EXPRESSION "check\\(s\\) failed;Vulkan device was lost;FAILED"
                         SKIP_REGULAR_EXPRESSION "no Vulkan: using OpenGL"
                         SKIP_RETURN_CODE 77 TIMEOUT 300 LABELS vulkan
                         ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1;ASAN_OPTIONS=detect_leaks=0;MHF_TEST_DISPLAY_RATE=60;MHF_PICTURE_ORDER=compare;MHF_FPS=60"
                         RESOURCE_LOCK ${pwork}/memstick-paced)
    add_test(NAME homebrew_motiontest_players4_rounds
             COMMAND hb_players_motiontest ${pwork}/motiontest.elf --memstick ${pwork}/memstick-players4r
                     --players 4 --rounds 10 --shows-picture)
    set_tests_properties(homebrew_motiontest_players4_rounds PROPERTIES
                         PASS_REGULAR_EXPRESSION "players: 4 player\\(s\\), 10 round"
                         FAIL_REGULAR_EXPRESSION "check\\(s\\) failed;Vulkan device was lost"
                         SKIP_RETURN_CODE 77 TIMEOUT 600 LABELS vulkan
                         ENVIRONMENT "SDL_VIDEO_DRIVER=offscreen;ASAN_OPTIONS=detect_leaks=0"
                         RESOURCE_LOCK ${pwork}/memstick-players4r RUN_SERIAL ON)
endif()

# Frame interpolation (docs/05-runtime-hle.md): motiontest with it on, pictures checked for even motion. In real
# time and with every picture written out, so alone (RUN_SERIAL).
if(TARGET mhf_psp_frontend)
    set(work ${CMAKE_CURRENT_BINARY_DIR}/motiontest_psp)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME homebrew_motiontest_interpolation
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/check_interpolation.py
                         $<TARGET_FILE:hb_motiontest> ${work}/motiontest.elf ${work}/memstick 60 90 120 180)
        set_tests_properties(homebrew_motiontest_interpolation PROPERTIES TIMEOUT 300 LABELS opengl
                             RESOURCE_LOCK ${work}/memstick RUN_SERIAL ON)
        # The same motion in 3D, by both designs of interpolation (the second, and the first with --v1).
        set(work3d ${CMAKE_CURRENT_BINARY_DIR}/motiontest3d_psp)
        foreach(design IN ITEMS v2 v1)
            set(flag)
            if(design STREQUAL "v1")
                set(flag --v1)
            endif()
            add_test(NAME homebrew_motiontest3d_interpolation_${design}
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/check_interpolation.py ${flag}
                             $<TARGET_FILE:hb_motiontest3d> ${work3d}/motiontest3d.elf ${work3d}/memstick 60 120)
            set_tests_properties(homebrew_motiontest3d_interpolation_${design} PROPERTIES TIMEOUT 300 LABELS opengl
                                 RESOURCE_LOCK ${work3d}/memstick RUN_SERIAL ON)
        endforeach()
        # All of it through the Vulkan renderer too (on lavapipe when VK_ICD_FILENAMES names no other driver).
        if(TARGET mhf_vulkan_headers)
            add_test(NAME homebrew_motiontest_interpolation_vulkan
                     COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/check_interpolation.py --renderer vulkan
                             $<TARGET_FILE:hb_motiontest> ${work}/motiontest.elf ${work}/memstick 60 90 120 180)
            set_tests_properties(homebrew_motiontest_interpolation_vulkan PROPERTIES TIMEOUT 300 LABELS vulkan
                                 RESOURCE_LOCK ${work}/memstick RUN_SERIAL ON)
            foreach(design IN ITEMS v2 v1)
                set(flag)
                if(design STREQUAL "v1")
                    set(flag --v1)
                endif()
                add_test(NAME homebrew_motiontest3d_interpolation_${design}_vulkan
                         COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/check_interpolation.py --renderer vulkan
                                 ${flag} $<TARGET_FILE:hb_motiontest3d> ${work3d}/motiontest3d.elf ${work3d}/memstick 60 120)
                set_tests_properties(homebrew_motiontest3d_interpolation_${design}_vulkan PROPERTIES TIMEOUT 300
                                     LABELS vulkan RESOURCE_LOCK ${work3d}/memstick RUN_SERIAL ON)
            endforeach()
        endif()
    endif()
endif()
