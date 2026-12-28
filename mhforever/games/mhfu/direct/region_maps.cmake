# Writes mhfu_region_maps.hpp: every disc's region map with the checksum of all that its direct code depends on, and the hooks.
#   cmake -DHEADER=<header> -DREGIONS=<folder> -DHOOKS=<hooks.txt> "-DFILES=<file>|<file>..." -DCHECKSUM=<checksum.cmake> -P region_maps.cmake
include("${CHECKSUM}") # its functions; it does nothing by itself without OUT and SAME_AS

set(maps "")
file(GLOB regions "${REGIONS}/*/symbols.toml")
list(SORT regions)
foreach(map IN LISTS regions)
    get_filename_component(folder "${map}" DIRECTORY)
    get_filename_component(disc "${folder}" NAME)
    mhf_checksum(sum "${FILES}|${HOOKS}|${map}")
    file(READ "${map}" text)
    if(text MATCHES "\\)map\"")
        message(FATAL_ERROR "${map} holds )map\", which ends the C++ string it is put into")
    endif()
    string(APPEND maps "    {\"${disc}\", \"${sum}\", R\"map(${text})map\"},\n")
endforeach()
file(STRINGS "${HOOKS}" lines REGEX "^[^#]")
set(hooks "")
foreach(line IN LISTS lines)
    string(APPEND hooks "\"${line}\", ")
endforeach()
file(WRITE "${HEADER}" "// Made by region_maps.cmake.\n#pragma once\n#include <string_view>\nnamespace mhf::mhfu {\n"
    "struct RegionMap {\n    std::string_view disc, version, symbols;\n};\ninline constexpr RegionMap kRegionMaps[] = {\n${maps}};\n"
    "inline constexpr const char *kHooks[] = {${hooks}};\n} // namespace mhf::mhfu\n")
