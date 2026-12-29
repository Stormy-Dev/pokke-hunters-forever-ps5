# Build dependencies of the PS5 titles (third_party/, not in git)

`toolchain/fetch-deps.sh` fetches them, each at the commit below, and puts our changes on top. toolchain/b.sh mounts
third_party/ at /om (titles) and at /work/third_party (RADV build).

| Folder | Source | Commit | Our change |
|---|---|---|---|
| PS5_Vulkan | https://github.com/mpereiraesaa/PS5_Vulkan | 27f6d6174891 | `tools/build-radv.sh` names our Mesa commit |
| PS5_Mesa | https://github.com/mpereiraesaa/PS5_Mesa | 01d70579b8d4 | `toolchain/patches/PS5_Mesa.patch`: shorter GPU waits (radv_ps5_queue_wait_seq), even display (wsi/videoout) |
| PS5_PayloadSDK | https://github.com/mihawk-99/PS5_PayloadSDK | 88d6e41ec7ee (the SDK itself is built from b83202be73e9) | none |
| RUFFLE5 (ps5-rust-title, ruffle-ps5-m1) | https://github.com/TheUnwelcomed/RUFFLE5 | c37d87e01a19 | none (title converter + signer) |

Docker: `toolchain/b.sh base` builds the base image from toolchain/base/Dockerfile (Arch Linux, its packages as of a fixed
day), `toolchain/b.sh image` the project's image on top of it, `toolchain/b.sh radv` RADV from our Mesa commit into
PS5_Vulkan/.deps/native/radv-release (incremental: only what changed is compiled).

A change to Mesa: commit it in third_party/PS5_Mesa, name the commit in PS5_Vulkan/tools/build-radv.sh, and write
toolchain/patches/PS5_Mesa.patch again (`git diff --binary 01d70579b8d4 HEAD`).

Licenses: PS5_Mesa MIT (parts under others, see its `docs/license.rst`); PS5_Vulkan and PS5_PayloadSDK as in their `LICENSE`
(and `NOTICE.md`); RUFFLE5 GPL-3.0-or-later. The app carries all of them in `licenses/`.

From RUFFLE5 also come the app's C library, `sce_module/libc.prx` (its builder, inputs and checksum: `ps5-rust-title/native-app/`), and
the first version of `ps5/shell/` and `ps5/tools/build-title.sh`, by way of OpenMCM2-PS5 (https://github.com/Stormy-Dev/openmcm2-ps5).

The game's icon on the home screen (`ps5/game/sce_sys/icon0.png`) was made for this project with an AI image generator; the other tiles are this project's own drawing.
The player can have the game's original icon there instead: the app makes it on the console from pictures of the player's own texture pack
(`ps5/game/tile_icon.hpp`). Neither the pack nor anything made from it is in a package or in this repository.
`ps5/game/tile/tile_helper.c` goes the way of PS5_ArtSwap (https://github.com/griches/PS5_ArtSwap, GPL-3.0-or-later) without code of it; the BC7 encoder in
`ps5/tools/make-background.c` (a tool for a home screen background, no package has one now) is theirs.
