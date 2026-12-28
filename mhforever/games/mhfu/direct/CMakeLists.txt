# The whole game as direct code, made by the program itself (docs/25-direct-code.md).
if(NOT TARGET mhf_psp_direct)
    return() # the same systems
endif()

# What decides how that code comes out and what it finds in the program: a file of it made with others is not used.
file(GLOB _direct CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/platforms/psp/direct/*.cpp ${PROJECT_SOURCE_DIR}/platforms/psp/direct/*.hpp)
set(MHFU_DIRECT_FILES ${MHF_CODE_FILES} ${MHF_MODULE_ABI_FILES} ${_direct}
    ${CMAKE_CURRENT_SOURCE_DIR}/game_translation.cpp ${CMAKE_CURRENT_SOURCE_DIR}/game_translation.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/game_code.cpp ${CMAKE_CURRENT_SOURCE_DIR}/game_code.hpp # what the translator is given:
    ${PROJECT_SOURCE_DIR}/platforms/psp/setup/disc.cpp ${PROJECT_SOURCE_DIR}/platforms/psp/setup/disc.hpp)
list(REMOVE_DUPLICATES MHFU_DIRECT_FILES)
list(FILTER MHFU_DIRECT_FILES EXCLUDE REGEX "\\.py$|recomp/main\\.cpp$|/find_poison\\.cpp$") # the PC's way of running the recompiler
set(MHFU_DIRECT_FILES ${MHFU_DIRECT_FILES} CACHE INTERNAL "")

string(REPLACE ";" "|" _files "${MHFU_DIRECT_FILES}")
file(GLOB _maps CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../regions/*/symbols.toml)
set(_header ${CMAKE_CURRENT_BINARY_DIR}/mhfu_region_maps.hpp)
add_custom_command(OUTPUT ${_header}
    COMMAND ${CMAKE_COMMAND} -DHEADER=${_header} -DREGIONS=${CMAKE_CURRENT_SOURCE_DIR}/../regions -DHOOKS=${CMAKE_CURRENT_SOURCE_DIR}/../hooks.txt
            "-DFILES=${_files}" -DCHECKSUM=${MHF_MODULE_DIR}/checksum.cmake -P ${CMAKE_CURRENT_SOURCE_DIR}/region_maps.cmake
    DEPENDS ${MHFU_DIRECT_FILES} ${_maps} ../hooks.txt region_maps.cmake ${MHF_MODULE_DIR}/checksum.cmake VERBATIM)

add_library(mhfu_direct STATIC EXCLUDE_FROM_ALL code_file.cpp game_translation.cpp ${_header})
target_include_directories(mhfu_direct PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(mhfu_direct PUBLIC mhf_psp_direct PRIVATE mhfu_poison_write)
mhf_target_warnings(mhfu_direct)

# The same from a disc image, for the setup of a console (platforms/psp/setup).
if(TARGET mhf_psp_setup)
    add_library(mhfu_game_code STATIC EXCLUDE_FROM_ALL game_code.cpp)
    target_link_libraries(mhfu_game_code PUBLIC mhf_psp_setup PRIVATE mhfu_direct)
    target_include_directories(mhfu_game_code PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    mhf_target_warnings(mhfu_game_code)
    if(MHF_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
        add_executable(test_mhfu_game_code ../tests/test_game_code.cpp)
        target_include_directories(test_mhfu_game_code PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_mhfu_game_code PRIVATE mhfu_game_code mhfu_direct)
        mhf_target_warnings(test_mhfu_game_code)
        add_test(NAME mhfu_game_code COMMAND test_mhfu_game_code)
        set_tests_properties(mhfu_game_code PROPERTIES LABELS requires_game_data SKIP_RETURN_CODE 77)
    endif()
endif()

if(NOT CMAKE_CROSSCOMPILING)
    # Developer-only, as mhf_recomp: the same translation from files.
    add_executable(mhfu_translate EXCLUDE_FROM_ALL translate_main.cpp)
    target_link_libraries(mhfu_translate PRIVATE mhfu_direct)
    mhf_target_warnings(mhfu_translate)
endif()

if(MHF_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    add_executable(test_mhfu_code_file ../tests/test_code_file.cpp)
    target_include_directories(test_mhfu_code_file PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
    target_link_libraries(test_mhfu_code_file PRIVATE mhfu_direct)
    mhf_target_warnings(test_mhfu_code_file)
    add_test(NAME mhfu_code_file COMMAND test_mhfu_code_file)
endif()

if(MHF_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME mhfu_direct_files COMMAND ${Python3_EXECUTABLE} -B ${MHF_MODULE_DIR}/tests/test_module_files.py ${PROJECT_SOURCE_DIR}
            --direct "${MHFU_DIRECT_FILES}")
    endif()
endif()
