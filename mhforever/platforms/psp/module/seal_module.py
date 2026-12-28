#!/usr/bin/env python3
"""Checks a linked game module and seals it (platforms/psp/module, docs/24-game-module.md).

usage: seal_module.py <linked .so> <module_imports.inc> <out>

It refuses what the program's loader would refuse on the player's system: thread-local data, constructors, imports the
program of that system does not offer, a second export, segments not on pages of 16 KB. The seal (game_module.hpp) is the
file's size and CRC-32.
"""
import os
import re
import struct
import sys
import zlib

SEAL_MAGIC, INFO_SYMBOL, PAGE = b"MHFSEAL1", "mhf_game_module", 0x4000
PT_LOAD, PT_TLS = 1, 7
SHT_RELA, SHT_REL, SHT_DYNSYM, SHT_RELR, SHF_ALLOC = 4, 9, 11, 19, 2
SYSTEM_AT = 73  # Info::system, after magic and abi
KNOWN_RELOCATIONS = {0, 1, 6, 7, 8}  # NONE, 64, GLOB_DAT, JUMP_SLOT, RELATIVE


def text(table, offset):
    return table[offset:table.index(b"\0", offset)].decode()


def allowed_imports(inc, defined):
    """The names module_imports.inc has for a compiler that defines these macros."""
    names, active = set(), [True]
    for line in inc.splitlines():
        if m := re.match(r"#if (!?)defined\((\w+)\)$", line):
            active.append((m[2] in defined) != (m[1] == "!"))
        elif line == "#else":
            active[-1] = not active[-1]
        elif line == "#endif":
            active.pop()
        elif line.startswith("#"):
            sys.exit(f"error: module_imports.inc: {line}: seal_module.py does not know this")
        elif all(active) and (m := re.match(r"MHF_IMPORT\((\w+)\)", line)):
            names.add(m[1])
    return names


def check(elf, inc):
    if elf[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<HH", elf, 16) != (3, 62):
        return ["not an x86-64 shared object"]
    phoff, shoff = struct.unpack_from("<QQ", elf, 32)
    phnum, _, shnum, shstrndx = struct.unpack_from("<HHHH", elf, 56)
    problems = []
    for i in range(phnum):
        kind, flags, _, vaddr, _, _, _, align = struct.unpack_from("<IIQQQQQQ", elf, phoff + 56 * i)
        if kind == PT_TLS:
            problems.append("thread-local data")
        if kind == PT_LOAD and align < PAGE:
            problems.append(f"segment at {vaddr:#x} aligned to {align:#x}")
        if kind == PT_LOAD and flags & 3 == 3:
            problems.append(f"segment at {vaddr:#x} is writable and executable")
    loads = [s for s in (struct.unpack_from("<IIQQQQQQ", elf, phoff + 56 * i) for i in range(phnum)) if s[0] == PT_LOAD]
    sections = [struct.unpack_from("<IIQQQQIIQQ", elf, shoff + 64 * i) for i in range(shnum)]
    data = lambda s: elf[s[4]:s[4] + s[5]]
    names = data(sections[shstrndx])
    exports, imports, frames, system = [], set(), None, None
    for s in sections:
        name = text(names, s[0])
        if s[2] & SHF_ALLOC and s[5] and s[1] in (14, 15, 16, SHT_REL, SHT_RELR):
            problems.append(f"section {name}")
        if name == ".eh_frame":
            frames = data(s)
        if s[1] == SHT_DYNSYM:
            strings = data(sections[s[6]])
            for name_at, info, _, index, value, _ in struct.iter_unpack("<IBBHQQ", data(s)):
                if name_at:
                    (exports.append if index else imports.add)(text(strings, name_at))
                if index and text(strings, name_at) == INFO_SYMBOL:
                    for load in loads:
                        if load[3] <= value < load[3] + load[5]:
                            system = text(elf, load[2] + value - load[3] + SYSTEM_AT)
        if s[1] == SHT_RELA and s[2] & SHF_ALLOC:
            kinds = {info & 0xFFFFFFFF for _, info, _ in struct.iter_unpack("<QQq", data(s))}
            if kinds - KNOWN_RELOCATIONS:
                problems.append(f"relocations of kinds {sorted(kinds - KNOWN_RELOCATIONS)}")
    if exports != [INFO_SYMBOL]:
        problems.append(f"exports {exports[:5]}, not only {INFO_SYMBOL}")
    if system not in ("linux", "ps5"):
        problems.append(f"made for {system!r}, not for linux or ps5")
    libcpp = system == "ps5" or any("NSt3__1" in name for name in imports)
    defined = [name for name, on in (("__PROSPERO__", system == "ps5"), ("_LIBCPP_VERSION", libcpp)) if on]
    allowed = allowed_imports(inc, defined)
    problems += [f"import {name}" for name in sorted(imports - allowed)]
    if frames is None or frames[-4:] != b"\0\0\0\0":
        problems.append("no complete unwind data")
    return problems


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    linked, imports, out = sys.argv[1:]
    with open(linked, "rb") as f:
        elf = f.read()
    with open(imports, encoding="utf-8") as f:
        inc = f.read()
    if problems := check(elf, inc):
        sys.exit(f"error: {linked} is no game module:\n  " + "\n  ".join(problems[:20]))
    with open(out + ".tmp", "wb") as f:
        f.write(elf)
        f.write(SEAL_MAGIC + struct.pack("<II", len(elf), zlib.crc32(elf)))
    os.replace(out + ".tmp", out)


if __name__ == "__main__":
    main()
