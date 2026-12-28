"""The files a game module's checksum counts (platforms/psp/module/CMakeLists.txt, platforms/psp/CMakeLists.txt) are all that
recompiled code and the recompiler bring in: one that is missing would let a module run that does not fit the program.

usage: test_module_files.py <source folder> <MHF_MODULE_ABI_FILES> <MHF_CODE_FILES>   (lists with ;)
       test_module_files.py <source folder> --direct <MHFU_DIRECT_FILES>      the same for direct code (docs/25-direct-code.md)
"""
import os
import re
import sys

root = sys.argv[1]
headers, code = sys.argv[2].split(";"), sys.argv[3].split(";")
FOLDERS = ["platforms/psp/runtime/include", "third_party/psprecomp/include", "platforms/psp/module", "platforms/psp/recomp", "platforms/psp/tools",
           "platforms/psp/direct", "games/mhfu/tools"]
MADE = {"code_version.hpp", "mhfu_region_maps.hpp"}  # made from the lists themselves


def includes(start):
    """Every file of ours that these files include, and theirs."""
    seen, todo = set(), [os.path.join(root, f) for f in start]
    while todo:
        path = os.path.realpath(todo.pop())
        if path in seen:
            continue
        seen.add(path)
        with open(path, encoding="utf-8") as f:
            text = f.read()
        for name in re.findall(r'^[ \t]*#[ \t]*include[ \t]*["<]([^">]+)[">]', text, re.M):
            places = [os.path.join(folder, name) for folder in [os.path.dirname(path)] + [os.path.join(root, f) for f in FOLDERS]]
            found = next((p for p in places if os.path.isfile(p)), None)
            if found:
                todo.append(found)
            elif ".hpp" in name and name not in MADE:
                sys.exit(f"{path}: {name} is in none of the folders this test knows")
    return seen


def check(what, needed, listed):
    listed = {os.path.realpath(p) for p in listed}
    missing = sorted(os.path.relpath(p, os.path.realpath(root)) for p in needed - listed)
    if missing:
        sys.exit(f"{what} does not count: {', '.join(missing)}")
    print(f"{what}: {len(listed)} files, all that is needed")


def with_sources(needed):
    """And the .cpp of every header of psprecomp and of the tools."""
    for header in sorted(needed):
        source = header.replace("/include/psprecomp/", "/src/").replace(".hpp", ".cpp")
        if source != header and os.path.isfile(source):
            needed |= includes([os.path.relpath(source, root)])
    return needed


INCLUDE = "platforms/psp/runtime/include/mhf/psp/"
if sys.argv[2] == "--direct":
    # What the program does when the code calls it (helpers.cpp, the loader) counts too, but not all that this includes.
    direct = "platforms/psp/direct"
    counted = {os.path.realpath(os.path.join(root, direct, f)) for f in os.listdir(os.path.join(root, direct)) if f.endswith((".cpp", ".hpp"))}
    translator = ["format.hpp", "function_writer.cpp", "translate.cpp", "file.cpp"]
    check("MHFU_DIRECT_FILES", counted | with_sources(includes([f"{direct}/{f}" for f in translator] + ["games/mhfu/direct/game_translation.cpp"]))
          | {os.path.realpath(os.path.join(root, f)) for f in ("games/mhfu/direct/game_code.cpp", "platforms/psp/setup/disc.cpp")}
          | includes([INCLUDE + "generated.hpp"]), code)
    sys.exit()
check("MHF_MODULE_ABI_FILES", includes([INCLUDE + "generated.hpp", INCLUDE + "resume.hpp", "platforms/psp/module/module_info.hpp"]), headers)
recomp = "platforms/psp/recomp"
check("MHF_CODE_FILES", with_sources(includes([f"{recomp}/{f}" for f in os.listdir(os.path.join(root, recomp)) if f.endswith((".cpp", ".hpp"))]
                                              + ["games/mhfu/tools/extract_overlays.cpp", "games/mhfu/tools/find_poison.cpp"])), code)
