# Direct code: recompiling without a compiler

A game module (`docs/24-game-module.md`) needs a PC with a compiler. A console has none, so the program can make the game's code
itself: it runs the same analysis of the executable and the overlays (`platforms/psp/recomp`) and writes x86-64 machine code
instead of C++. The player only provides the disc image. For Linux and the PS5 (System V calling convention); every other system
keeps the C++ way, which stays the default everywhere.

| Where | What |
|---|---|
| `platforms/psp/recomp/programs.*` | from the game's files to analysed programs, shared with `mhf_recomp` |
| `platforms/psp/direct/translate.*`, `function_writer.*` | analysed functions to machine code |
| `platforms/psp/direct/file.*` | the file it is kept in |
| `platforms/psp/direct/image.*`, `helpers.*` | loading it, and what it calls in the program |
| `games/mhfu/direct/` | the whole of Freedom Unite: `translate_game`, and `mhfu_translate` for a PC |
| `games/mhfu/direct/code_file.*` | that file from the look whether it fits to the loader: read once a start, times in the log |
| `games/mhfu/direct/game_code.*` | from a checked disc image to that file, with progress and a way to stop (`platforms/psp/setup`) |

## The code

- Guest registers live in the `Context`, always: nothing has to be saved around a call, an exception or a thread switch, and the
  host sees what it sees with C++. Host registers hold the context, the runtime, the guest's RAM and the table.
- Calls and jumps between the functions of one program are direct. Everything outside goes through a table that the loader fills
  and that lies at a fixed distance before the code, so the file holds no address of the program and runs wherever it is loaded.
- Nearly all instructions have a template. The rest (most of the VFPU's arithmetic, rare ones) call the interpreter's step for
  that one instruction. Memory accesses outside RAM take the same slow path as in C++.
- What the C++ way leaves to the interpreter (data read as code) is left to it here too. A function the translator cannot write
  goes there as well and is listed in `Translation::interpreted`; for a game both lists must be the same.
- A function that ends in a jump to an address leaves nothing on the host's stack, so code that goes on from function to function
  for ever does not fill it: within a program the jump goes past the way in, into another one the way in is left first
  (`write_jump`).
- Every function has a frame of the same size, so one unwind record is right for all, and an exception from the runtime passes
  through as through any other code. The loader makes and registers it.
- A function with more than 48 places to return to is resumed by the code itself, where C++ uses `abi::resume`.

## The file

All programs in one file, with its size and a CRC-32 at the end. Before any of it is used the loader compares:

- the system, the layout and the size of `Context`,
- the version: a checksum over the translator, the analysis, `platforms/psp/direct` with the helpers, the headers with `Context`
  and `GuestMemory`, what reads the overlays from the disc, `games/mhfu/hooks.txt` and the release's region map without `[data]`
  (`games/mhfu/direct/CMakeLists.txt`; the test `mhfu_direct_files` fails when a file is not counted),
- the disc and the SHA-256 of the `executable.elf` that is about to run.

The header also has the SHA-256 of all overlays, code and data: jump tables are data, and two images of a release may differ
there with the same executable. The loader does not read the disc for it. `make_game_code` does and keeps a file only when it was
made from the same ones, so it is to be called for every image but the one of the last start.

An old file is simply made again. The seal finds damage, not intent: as with a game module, whoever can write the file can run
code in the program. Pages are written first and executable afterwards, never both. The file is made from a disc, so it is never
committed and never given away.

## Kept in one place

`games/mhfu/hooks.txt` lists the hooks, and `games/mhfu/tools/poison_write.cpp` finds the poison's damage in the quest's code, for
this way and for `prepare.py`.

## Tests

- Every homebrew program runs three ways: C++, interpreter, direct (`homebrew_<name>_direct`).
- `psp_direct_code`: random instructions against the interpreter; small random programs of every kind of branch, with patches on and
  off; a jump table, also one the game changed; overlays that take each other's place; exceptions through nested functions; returns
  to another call at several depths; a million jumps from function to function; every allocation of the loader failing in turn;
  files that do not fit; and the pages' permissions. Known differences of the interpreter from both kinds of code:
  it does not trap an overflow of `add` and `sub`, and it lacks the NaN of infinity times zero in `mul.s`.
- `mhfu_code_file`: a file that changed after the look, and every allocation failing in turn.
- `mhfu_game_code`: the whole way from a disc image (`MHF_TEST_ISO_<disc id>` names one; skipped without), and that an
  image with one changed word of overlay data has its code made again.
- With a disc: `mhfu_translate --disc <id> --exe <executable.elf> --overlays <overlays.toml> --out <file>`, and that file as
  `MHF_GAME_MODULE` of a program built with `MHF_MHFU_MODULE`.
