# Game modules: a game's recompiled code as a file the program loads at start (docs/24-game-module.md). Linux and the PS5.
set(MHF_MODULE_DIR ${CMAKE_CURRENT_SOURCE_DIR} CACHE INTERNAL "")

# What recompiled code is compiled against: a module and a program that differ in one of these do not fit together. Every
# header of ours that generated.hpp and resume.hpp bring in (test psp_module_files). Not module_imports.inc: the loader looks
# every import up by its name, which has its parameters in it, and what it returns is in these headers.
set(MHF_MODULE_ABI_FILES ${CMAKE_CURRENT_SOURCE_DIR}/module_info.hpp
    ${PROJECT_SOURCE_DIR}/platforms/psp/runtime/include/mhf/psp/abi.hpp
    ${PROJECT_SOURCE_DIR}/platforms/psp/runtime/include/mhf/psp/generated.hpp
    ${PROJECT_SOURCE_DIR}/platforms/psp/runtime/include/mhf/psp/resume.hpp
    ${PROJECT_SOURCE_DIR}/third_party/psprecomp/include/psprecomp/allegrex_context.hpp
    ${PROJECT_SOURCE_DIR}/third_party/psprecomp/include/psprecomp/guest_memory.hpp CACHE INTERNAL "")

# The compiler's flags that recompiled code depends on (checksum.cmake, mhf_code_flags), as the main CMakeLists.txt sets them.
# The program expects these of a module, a module counts the ones it was really made with.
set(MHF_MODULE_CODE_FLAGS "-ffp-contract=off -fno-fast-math" CACHE INTERNAL "")

# mhf_compile_flags(<variable> <target>): all flags of that target's C++ code, for use in a command.
function(mhf_compile_flags out target)
    string(TOUPPER "${CMAKE_BUILD_TYPE}" config)
    set(${out} "${CMAKE_CXX_FLAGS} ${CMAKE_CXX_FLAGS_${config}}|$<JOIN:$<TARGET_PROPERTY:${target},COMPILE_OPTIONS>,|>|-D$<JOIN:$<TARGET_PROPERTY:${target},COMPILE_DEFINITIONS>,|-D>" PARENT_SCOPE)
endfunction()

if(MHF_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME psp_module_files COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_module_files.py
            ${PROJECT_SOURCE_DIR} "${MHF_MODULE_ABI_FILES}" "${MHF_CODE_FILES}")
    endif()
    add_test(NAME psp_module_checksum COMMAND ${CMAKE_COMMAND} -DDIR=${CMAKE_CURRENT_BINARY_DIR}/checksum_test -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_checksum.cmake)
endif()

# The rest is for the systems that load modules.
if(NOT UNIX OR APPLE OR ANDROID OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|amd64|AMD64")
    return()
endif()

# The program's side: the loader and what a module may import.
add_library(mhf_psp_module STATIC EXCLUDE_FROM_ALL module_image.cpp module_host.cpp)
target_include_directories(mhf_psp_module PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(mhf_psp_module PUBLIC mhf_psp_runtime)
mhf_target_warnings(mhf_psp_module)

# mhf_module_abi(<target> [DISC <id>] [FORMATS <list> FORMATS_DISC <id>] <file>...): makes module_abi.hpp for that program or module,
# from the headers above and these files (the recompiler's version and the disc's region map). A program that plays several discs
# has one for each: with DISC the header is module_abi_<id>.hpp and the macro MHF_MODULE_ABI_<id>. FORMATS: the game's
# module_formats.txt, which numbers a disc's checksums (<macro>_FORMAT). EXECUTABLE: a file with the SHA-256 of the executable.elf
# the code is from, and FLAGS: the flags it is compiled with, both for a module (the first is MHF_MODULE_EXECUTABLE).
function(mhf_module_abi target)
    cmake_parse_arguments(ARG "" "DISC;FORMATS;FORMATS_DISC;EXECUTABLE;FLAGS" "" ${ARGN})
    if(NOT ARG_FLAGS)
        set(ARG_FLAGS "${MHF_MODULE_CODE_FLAGS}")
    endif()
    set(formats "-DFLAGS=${ARG_FLAGS}")
    if(ARG_FORMATS)
        list(APPEND formats -DDISC=${ARG_FORMATS_DISC} -DFORMATS=${ARG_FORMATS})
    endif()
    if(ARG_EXECUTABLE)
        list(APPEND formats -DEXECUTABLE=${ARG_EXECUTABLE})
    endif()
    set(suffix "")
    if(ARG_DISC)
        string(MAKE_C_IDENTIFIER _${ARG_DISC} suffix)
    endif()
    set(dir ${CMAKE_CURRENT_BINARY_DIR}/${target}_abi)
    set(header ${dir}/module_abi${suffix}.hpp)
    set(files ${MHF_MODULE_ABI_FILES} ${ARG_UNPARSED_ARGUMENTS})
    string(REPLACE ";" "|" list "${files}")
    add_custom_command(OUTPUT ${header}
        COMMAND ${CMAKE_COMMAND} -DOUT=${header} -DNAME=MHF_MODULE_ABI${suffix} "-DFILES=${list}" ${formats} -P ${MHF_MODULE_DIR}/checksum.cmake
        DEPENDS ${files} ${ARG_FORMATS} ${ARG_EXECUTABLE} ${MHF_MODULE_DIR}/checksum.cmake mhf_code_version VERBATIM)
    target_sources(${target} PRIVATE ${header})
    target_include_directories(${target} PRIVATE ${dir})
endfunction()

# mhf_add_game_module(<target> CODE <static library> PROGRAMS <function> DISC <id> OUTPUT <file name> EXECUTABLE <file> [ABI <arguments of mhf_module_abi>...])
function(mhf_add_game_module target)
    cmake_parse_arguments(ARG "" "CODE;PROGRAMS;DISC;OUTPUT;EXECUTABLE" "ABI" ${ARGN})
    find_program(MHF_LLD NAMES ld.lld REQUIRED)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_library(${target}_entry OBJECT EXCLUDE_FROM_ALL ${MHF_MODULE_DIR}/module_entry.cpp)
    target_include_directories(${target}_entry PRIVATE ${MHF_MODULE_DIR})
    target_link_libraries(${target}_entry PRIVATE mhf_psp_runtime)
    target_compile_definitions(${target}_entry PRIVATE MHF_MODULE_PROGRAMS=${ARG_PROGRAMS} MHF_MODULE_DISC=${ARG_DISC})
    target_compile_options(${target}_entry PRIVATE -fPIC -fno-sanitize=all)
    mhf_compile_flags(flags ${ARG_CODE})
    mhf_module_abi(${target}_entry FLAGS "${flags}" EXECUTABLE ${ARG_EXECUTABLE} ${ARG_ABI})
    set(out ${CMAKE_CURRENT_BINARY_DIR}/${ARG_OUTPUT})
    # The linker itself: a compiler would add its start files and libraries. Pages of 16 KB are the PS5's.
    add_custom_command(OUTPUT ${out}
        COMMAND ${MHF_LLD} -m elf_x86_64 -shared -Bsymbolic -z max-page-size=16384 -z common-page-size=16384 -z text --hash-style=sysv
                --strip-debug --version-script ${MHF_MODULE_DIR}/module.map -o ${out}.linked
                $<TARGET_OBJECTS:${target}_entry> --whole-archive $<TARGET_FILE:${ARG_CODE}>
        COMMAND ${Python3_EXECUTABLE} ${MHF_MODULE_DIR}/seal_module.py ${out}.linked ${MHF_MODULE_DIR}/module_imports.inc ${out}
        COMMAND ${CMAKE_COMMAND} -E rm ${out}.linked
        DEPENDS ${target}_entry $<TARGET_OBJECTS:${target}_entry> ${ARG_CODE} $<TARGET_FILE:${ARG_CODE}> ${MHF_MODULE_DIR}/module.map
                ${MHF_MODULE_DIR}/module_imports.inc ${MHF_MODULE_DIR}/seal_module.py
        COMMENT "Linking the game module ${ARG_OUTPUT}" VERBATIM COMMAND_EXPAND_LISTS)
    add_custom_target(${target} DEPENDS ${out})
    set_target_properties(${target} PROPERTIES MODULE_FILE ${out})
endfunction()

if(MHF_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
    find_program(MHF_LLD NAMES ld.lld)
    find_package(Python3 COMPONENTS Interpreter)
    if(MHF_LLD AND Python3_Interpreter_FOUND)
        # A made-up module, without game data: the way in and out, exceptions through its code, and damaged files.
        add_library(mhf_mini_module_code STATIC tests/mini_module.cpp)
        target_link_libraries(mhf_mini_module_code PRIVATE mhf_psp_runtime)
        target_compile_options(mhf_mini_module_code PRIVATE -fPIC -O1 -fno-sanitize=all)
        mhf_add_game_module(mhf_mini_module CODE mhf_mini_module_code PROGRAMS mini_programs DISC TEST00001 OUTPUT mini-module.so
            EXECUTABLE ${CMAKE_CURRENT_SOURCE_DIR}/tests/mini_executable.txt)
        add_executable(test_game_module tests/test_game_module.cpp)
        target_include_directories(test_game_module PRIVATE ${PROJECT_SOURCE_DIR}/tests/support)
        target_link_libraries(test_game_module PRIVATE mhf_psp_module)
        mhf_module_abi(test_game_module)
        mhf_target_warnings(test_game_module)
        add_dependencies(test_game_module mhf_mini_module)
        add_test(NAME psp_game_module COMMAND test_game_module ${CMAKE_CURRENT_BINARY_DIR}/mini-module.so)
    endif()
endif()
