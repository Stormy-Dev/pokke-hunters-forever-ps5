# One checksum over what files say, as a game module and its program compare it (docs/24-game-module.md).
#   cmake -DOUT=<header> -DNAME=<macro> "-DFILES=<file>|<file>..." [-DTEXT=<file>] [-DDISC=<id> -DFORMATS=<module_formats.txt>]
#         [-DFLAGS=<compiler flags>] -P checksum.cmake
#     the checksum as that macro (and alone in the text file), and as <macro>_FORMAT its number in the list (0: not there)
#   cmake "-DFILES=..." "-DSAME_AS=<file>|<file>..." -P checksum.cmake      an error when the two differ
#         [-DFLAGS=<compiler flags> -DSAME_FLAGS=<compiler flags>]           (or these)
#
# Left out is only what cannot change recompiled code: line ends; in C++ the lines that are nothing but a comment; in a
# region map (.toml) comments and [data], which the host reads and the recompiler does not. In doubt a file counts as it is.

function(mhf_file_text out file)
    file(READ "${file}" text)
    string(REPLACE "\r" "" text "${text}")
    set(text "\n${text}\n")
    if(file MATCHES "\\.[hc]pp$")
        # Not with block comments, raw strings, or a line that goes on into a comment or an empty line: there a line is not
        # by itself what it looks like.
        if(NOT text MATCHES "/\\*|R\"|\\\\\n[ \t]*(//|\n)")
            string(REGEX REPLACE "\n[ \t]*//([^\n]*[^\\\n])?(\n[ \t]*//([^\n]*[^\\\n])?)*\n" "\n\n" text "${text}")
            string(REGEX REPLACE "\n([ \t]*\n)+" "\n" text "${text}")
        endif()
    elseif(file MATCHES "\\.toml$")
        # As mini_toml.hpp reads it: a # outside quotes starts a comment, spaces around a line do not count.
        string(REGEX REPLACE "\n([^\"#\n]*)#[^\n]*" "\n\\1" text "${text}")
        string(REGEX REPLACE "\n([^\"#\n]*\"[^\"\n]*\"[^\"#\n]*)#[^\n]*" "\n\\1" text "${text}")
        string(REGEX REPLACE "[ \t]*\n[ \t\n]*" "\n" text "${text}")
        string(REGEX REPLACE "\n\\[data\\](\n[^[\n][^\n]*)*\n" "\n" text "${text}")
    endif()
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# What of a compiler's flags (between them ; | or spaces) can change what recompiled code does: all but the ones known not to.
# A flag given twice counts where it was last.
function(mhf_code_flags out flags)
    string(REGEX REPLACE "[ |]+" ";" flags "${flags}")
    set(kept "")
    set(skip FALSE)
    foreach(f IN LISTS flags)
        if(skip)
            set(skip FALSE)
        elseif(f MATCHES "^(-I|-isystem|-isysroot|--sysroot)$")
            set(skip TRUE) # its folder comes next
        elseif(f MATCHES "^-W[pal],")
            list(APPEND kept "${f}") # not a warning
        elseif(NOT f MATCHES "^(-O[0-3sgz]?|-g.*|-w|-W.*|-pedantic.*|-pipe|-I.+|-isystem.+|--sysroot=.*|-f(PIC|pic|PIE|pie)|-D)$" AND
               NOT f MATCHES "^-f(no-)?(sanitize|omit-frame-pointer|diagnostics|color-diagnostics|visibility|stack-protector)" AND
               NOT f MATCHES "^-f(file|macro|debug)-prefix-map=" AND
               NOT f MATCHES "^-D(NDEBUG|MHF_FIBER_ASM|MHF_GLES)$")
            list(REMOVE_ITEM kept "${f}")
            list(APPEND kept "${f}")
        endif()
    endforeach()
    string(REPLACE ";" " " kept "${kept}")
    set(${out} "${kept}" PARENT_SCOPE)
endfunction()

# The checksum of the files and, when there is a third argument, of those compiler flags.
function(mhf_checksum out files)
    string(REPLACE "|" ";" files "${files}")
    set(sums "")
    foreach(f IN LISTS files)
        mhf_file_text(text "${f}")
        string(SHA256 sum "${text}")
        string(APPEND sums "${sum}\n")
    endforeach()
    if(ARGC GREATER 2)
        mhf_code_flags(flags "${ARGV2}")
        string(APPEND sums "flags ${flags}\n")
    endif()
    string(SHA256 sum "${sums}")
    set(${out} "${sum}" PARENT_SCOPE)
endfunction()

# The number of a disc's checksum in module_formats.txt, 0 when it is not there.
function(mhf_format_number out formats disc sum)
    file(READ "${formats}" list)
    if("\n${list}" MATCHES "\n${disc} +([0-9]+) +${sum}[ \r\n]")
        set(${out} ${CMAKE_MATCH_1} PARENT_SCOPE)
    else()
        set(${out} 0 PARENT_SCOPE)
    endif()
endfunction()

if(OUT)
    if(DEFINED FLAGS)
        mhf_checksum(sum "${FILES}" "${FLAGS}")
    else()
        mhf_checksum(sum "${FILES}")
    endif()
    set(number 0)
    if(FORMATS)
        mhf_format_number(number "${FORMATS}" "${DISC}" ${sum})
    endif()
    set(executable "")
    if(EXECUTABLE)
        file(STRINGS "${EXECUTABLE}" executable LIMIT_COUNT 1)
        string(LENGTH "${executable}" length)
        if(NOT executable MATCHES "^[0-9a-f]+$" OR NOT length EQUAL 64)
            message(FATAL_ERROR "${EXECUTABLE} is no SHA-256 of an executable.elf: run games/mhfu/tools/prepare.py again.")
        endif()
        set(executable "#define MHF_MODULE_EXECUTABLE \"${executable}\"\n")
    endif()
    file(WRITE "${OUT}" "// Made by checksum.cmake.\n#pragma once\n#define ${NAME} \"${sum}\"\n#define ${NAME}_FORMAT ${number}\n${executable}")
    if(TEXT)
        file(WRITE "${TEXT}" "${sum}\n")
    endif()
elseif(SAME_AS)
    mhf_checksum(sum "${FILES}")
    mhf_checksum(other "${SAME_AS}")
    if(NOT sum STREQUAL other)
        message(FATAL_ERROR "The recompiled code was made by another version (${FILES}): run games/mhfu/tools/prepare.py again.")
    endif()
    mhf_code_flags(flags "${FLAGS}")
    mhf_code_flags(same_flags "${SAME_FLAGS}")
    if(NOT flags STREQUAL same_flags)
        message(FATAL_ERROR "The recompiled code would be compiled with the flags \"${flags}\", the program expects \"${same_flags}\" "
            "(MHF_MODULE_CODE_FLAGS in platforms/psp/module/CMakeLists.txt).")
    endif()
endif()
