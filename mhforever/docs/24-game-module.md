# Game modules: a program without recompiled code

The usual program of a game holds the game's recompiled code (`docs/02-architecture.md`). For a system whose packages must not
carry code made from a disc (the PS5 homebrew), Freedom Unite can also be built as two files:

- **The program**, with the runtime, the renderers and the host code, and no recompiled code. It needs no disc to build: the
  region data it reads comes from the region map alone.
- **The game module** `mhfu-<disc>.so`, the recompiled code. Each player makes it from their own copy. It is never committed and
  never given away.

The linked-in build stays the default and is not changed by any of this.

## Building

`-DMHF_MHFU_MODULE=ON` builds the program without the code (target `mhfu`), for the release `MHF_MHFU_DISC`. With
`-DMHF_MHFU_GENERATED=<folder>` as well, the target `mhfu_module` makes the module. A cross build cannot run the tool that writes
the region data header: make it with `mhfu_test_region_data` and name its folder in `MHF_MHFU_REGION_DATA`.

The program takes the module from `MHF_GAME_MODULE`, or from beside itself.

## One program for several releases

`-DMHF_MHFU_DISC="ULUS10391;ULES01213"` builds one program for both releases; each still has its own module. The program reads the
disc's product code from the disc image and chooses the release once, at its start, before anything reads region data. Its
`mhfu_region_data.hpp` comes from `mhfu_test_region_data --choice <folder> <symbols.toml>...`: the entries are used as before, and
what is the same on every disc stays a constant (`mhf/psp/region_data.hpp`). Region data read before the choice, by a static
object for example, ends the program with a message.

- `if constexpr` and constants work with what the discs share: whether an entry is mapped, mostly, and some values. For an entry
  only some of them map it does not compile: use a plain `if`.
- A host with a `main` of its own calls `choose_disc` before `load_game_module`.
- In a cross build `MHF_MHFU_REGION_DATA` holds the `--choice` header. A module does not depend on which other releases the
  program plays.
- FUComplete is not one of several: its disc has the Japanese release's product code.

## The module

An x86-64 ELF shared object (`platforms/psp/module`), linked with `-Bsymbolic` on pages of 16 KB, without thread-local data and
without constructors. It exports one symbol, `mhf_game_module` (`Info` in `module_info.hpp`), and imports only what
`module_imports.inc` lists: the functions of `abi.hpp`, the slow paths of guest memory, the compiler's support and a few functions
of the C library. `seal_module.py` checks all that when the module is made, and seals the file with its size and CRC-32.

## What makes a module an old one

Recompiled code reads `Context` and `GuestMemory` inline, and of `Runtime` the interrupt flag at its very start (`RuntimeHead` in
`abi.hpp`). Program and module must agree on these and on the code itself, so both carry one checksum (`checksum.cmake`) over:

- the headers `generated.hpp` and `resume.hpp` bring in, and `module_info.hpp`,
- the recompiler's sources, the scripts that run it, the list of hooks (`games/mhfu/hooks.txt`) and what reads the overlays from the disc image,
- the compiler's flags that can change what the code does (`mhf_code_flags`): the program expects `MHF_MODULE_CODE_FLAGS`, a build
  with others stops before the code is compiled,
- the release's region map without `[data]`, which only the host reads.

Comment lines in C++ and comments in the map do not count. Changes to the runtime, the renderers, the host code and `[data]` leave
a player's module as good as it was; a change to one of the above means that every player makes it again. The loader checks the
rest by itself: imports by their names, the sizes of what is read inline, the system.

Another edition of the same disc has the same number and may have the same entry point. So `mhf_recomp` writes the SHA-256 of the
`executable.elf` it read to `mhfu_executable.txt`, the module carries it, and `load_game_module` compares it with the file the
program is about to run, before any code of the module does. Both must come from the same preparation of the same image: an
executable that another tool decrypted can differ in bytes that do not matter and is refused too. An image with that executable and changed overlays is not noticed: the module is only made for the image it was
prepared from.

For the recompiler and the map the module counts what its code was made with, not what is there when it is compiled:
`mhf_recomp` writes `mhfu_code_version.txt` and `mhfu_symbols.toml` beside the code. Code from another version stops the build
of the module before it is compiled. The observations of poison that `prepare.py` finds in the player's overlays are not in that
map: they follow from it, the scripts and the disc. The program finds the register they need at the store itself
(`damage/hud.hpp`), and runs a module without them too.

`games/mhfu/module_formats.txt` numbers the checksums of each release, for the message a player gets. The test
`mhfu_module_format_<disc>` fails when today's checksum is not the last one there, and prints the line to add: so nobody makes
all modules old without knowing it. `psp_module_files` fails when a header or source that counts is not in the list.

What the checksum cannot see: a function of `abi.hpp` that keeps its declaration and means something else. Change the declaration
with the meaning, or a comment behind code in `abi.hpp` (that counts).

## Loading

`module_image.cpp` reads the file and checks everything against its bounds, then in this order: the seal, the module's system,
disc and checksum, its imports. Only then does it relocate the image, set each page to what its segment says (never writable and
executable at once) and register the unwind data, as the runtime's exceptions pass through recompiled code. It says which it is:
missing, damaged, of another version (it names both), from another disc or from another `executable.elf`.

`psp_game_module` tests this with a made-up module, including thousands of changed files; run it with ASan as well. The seal is
against accidents, not against malice: a module is a program the player runs, like any other.
