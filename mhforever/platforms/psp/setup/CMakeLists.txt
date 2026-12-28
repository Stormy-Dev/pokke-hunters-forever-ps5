# Setting a game up on the machine that plays it, from the player's own files: finding the disc
# image and a texture pack, checking them, the plain executable, the code overlays. No window, nothing of one platform.

# The releases, from their region.toml.
set(_releases "")
foreach(disc IN ITEMS ULUS10391 ULES01213)
    set(_toml ${PROJECT_SOURCE_DIR}/games/mhfu/regions/${disc}/region.toml)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_toml})
    file(STRINGS ${_toml} _lines)
    foreach(key IN ITEMS disc_id disc_version market encrypted_executable.size encrypted_executable.sha1 dev_executable.size
                         dev_executable.sha1 dev_executable.elf_size dev_executable.elf_sha1 code_overlays.files code_overlays.sha1)
        set(_v_${key} "")
    endforeach()
    set(_section "")
    set(_prints "")
    foreach(line IN LISTS _lines)
        if(line MATCHES "^\\[\\[?([a-z_]+)\\]")
            set(_section "${CMAKE_MATCH_1}.")
        elseif(line MATCHES "^([a-z0-9_]+) *= *\"?([^\"#]*)\"?")
            string(STRIP "${CMAKE_MATCH_2}" _value)
            set(_v_${_section}${CMAKE_MATCH_1} "${_value}")
            if("${_section}${CMAKE_MATCH_1}" STREQUAL "other_prints.sha1")
                string(APPEND _prints "{${_v_other_prints.size}ULL, \"${_value}\"}, ")
            endif()
        endif()
    endforeach()
    foreach(key IN ITEMS disc_id encrypted_executable.sha1 dev_executable.sha1 dev_executable.elf_sha1 code_overlays.sha1)
        if("${_v_${key}}" STREQUAL "")
            message(FATAL_ERROR "${_toml}: ${key} is missing")
        endif()
    endforeach()
    string(APPEND _releases "{\"${_v_disc_id}\", \"${_v_disc_version}\", \"${_v_market}\", {${_v_encrypted_executable.size}ULL, \"${_v_encrypted_executable.sha1}\", "
        "${_v_dev_executable.size}ULL, \"${_v_dev_executable.sha1}\", ${_v_dev_executable.elf_size}ULL, \"${_v_dev_executable.elf_sha1}\", {${_prints}}}, "
        "\"${_v_code_overlays.files}\", \"${_v_code_overlays.sha1}\"},\n")
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/setup_releases.inc CONTENT "${_releases}")

if(NOT TARGET mhf_prx) # the runtime may have added it
    add_subdirectory(${PROJECT_SOURCE_DIR}/third_party/ppsspp_prx ${PROJECT_BINARY_DIR}/third_party/ppsspp_prx)
endif()

# The executable is prepared by the installer's own code: the same files, compiled here too.
set(_installer ${PROJECT_SOURCE_DIR}/launcher/native)
add_library(mhf_psp_setup STATIC
    disc.cpp files.cpp places.cpp releases.cpp search.cpp
    ${_installer}/install/executable_preparation.cpp ${_installer}/install/prx_decryptor.cpp ${_installer}/hash.cpp)
target_include_directories(mhf_psp_setup PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_include_directories(mhf_psp_setup PUBLIC ${_installer})
target_link_libraries(mhf_psp_setup PUBLIC mhf_psp_tools PRIVATE mhf_prx mhf_texture_pack)
mhf_target_warnings(mhf_psp_setup)

if(MHF_BUILD_TESTS)
    add_executable(test_console_setup tests/test_console_setup.cpp)
    target_include_directories(test_console_setup PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_console_setup PRIVATE mhf_psp_setup)
    mhf_target_warnings(test_console_setup)
    add_test(NAME psp_console_setup COMMAND test_console_setup)

    # With the player's own discs: MHF_TEST_ISO_<disc id> names an image. Skipped without; never in CI.
    add_executable(test_console_setup_discs tests/test_console_setup_discs.cpp)
    target_include_directories(test_console_setup_discs PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_console_setup_discs PRIVATE mhf_psp_setup psprecomp_core)
    mhf_target_warnings(test_console_setup_discs)
    add_test(NAME psp_console_setup_discs COMMAND test_console_setup_discs)
    set_tests_properties(psp_console_setup_discs PROPERTIES LABELS requires_game_data SKIP_RETURN_CODE 77)
endif()
