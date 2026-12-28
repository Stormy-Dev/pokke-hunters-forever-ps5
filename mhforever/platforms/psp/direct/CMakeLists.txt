# Recompiled code as machine code, made by the program itself (docs/25-direct-code.md): x86-64, Linux and the PS5.
if(NOT TARGET mhf_psp_module)
    return() # the same systems
endif()

add_library(mhf_psp_direct STATIC EXCLUDE_FROM_ALL file.cpp function_writer.cpp helpers.cpp image.cpp translate.cpp)
target_include_directories(mhf_psp_direct PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/src) # interpreter.hpp
target_link_libraries(mhf_psp_direct PUBLIC mhf_psp_recomp mhf_psp_module)
mhf_target_warnings(mhf_psp_direct)

if(MHF_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    # Translates a homebrew program and runs it (homebrew/CMakeLists.txt).
    add_executable(mhf_direct_homebrew tests/direct_homebrew.cpp)
    target_link_libraries(mhf_direct_homebrew PRIVATE mhf_psp_direct)
    mhf_target_warnings(mhf_direct_homebrew)
    mhf_psp_copy_fonts(mhf_direct_homebrew)
    add_executable(test_direct_code tests/test_direct_code.cpp)
    target_include_directories(test_direct_code PRIVATE ${PROJECT_SOURCE_DIR}/tests/support ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/src)
    target_link_libraries(test_direct_code PRIVATE mhf_psp_direct)
    mhf_target_warnings(test_direct_code)
    add_test(NAME psp_direct_code COMMAND test_direct_code)
endif()
