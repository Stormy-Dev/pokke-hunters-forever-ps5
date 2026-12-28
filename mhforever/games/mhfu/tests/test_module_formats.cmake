# cmake -DDISC=<id> -DFORMATS=<module_formats.txt> "-DFILES=<file>|<file>..." "-DFLAGS=<compiler flags>" -P test_module_formats.cmake
# The release's last line in the list is today's checksum, and its numbers go up by one.
include(${CMAKE_CURRENT_LIST_DIR}/../../../platforms/psp/module/checksum.cmake)
mhf_checksum(sum "${FILES}" "${FLAGS}")
file(STRINGS "${FORMATS}" lines REGEX "^${DISC} ")
set(last 0)
set(listed "")
foreach(line IN LISTS lines)
    if(NOT line MATCHES "^${DISC} ([0-9]+) ([0-9a-f]+) [^ ]")
        message(FATAL_ERROR "${FORMATS}: not \"<disc> <number> <checksum> <what changed>\": ${line}")
    endif()
    set(number ${CMAKE_MATCH_1})
    set(listed ${CMAKE_MATCH_2})
    math(EXPR next "${last} + 1")
    if(NOT number EQUAL next)
        message(FATAL_ERROR "${FORMATS}: ${DISC} ${number} comes after ${last}")
    endif()
    set(last ${number})
endforeach()
if(NOT listed STREQUAL sum)
    math(EXPR next "${last} + 1")
    message(FATAL_ERROR "The checksum of ${DISC}'s game module has changed: every player must make the module again. "
        "Something that recompiled code depends on was changed: its headers, the recompiler, the region map or the compiler's flags "
        "(docs/24-game-module.md, \"What makes a module an old one\"). If that is not meant, take it back. If it is, add to ${FORMATS}:\n"
        "  ${DISC} ${next} ${sum} <what changed>")
endif()
message("${DISC}: format ${last}")
