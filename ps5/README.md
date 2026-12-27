# Pokke Hunters Forever: an unofficial offshoot of MHForever for the PS5

An unofficial port of [MHForever](https://github.com/Mango77x/MHForever) (GPL-3) to a jailbroken PS5 as a native
homebrew title. It is not MHForever's own build: report problems here, not to MHForever. No game data is in this
repository or in any package: the game code is recompiled from your own disc image on your own machine.

Status: Monster Hunter Freedom Unite (US `ULUS10391` and EU `ULES01213`, one title built for the disc you own), Vulkan renderer at 4K with frame
interpolation to 120 pictures per second, split screen for up to four players on one console.

## What you need

- A PS5 with a working jailbreak (tested: PS5 Digital, firmware 13.60, kstuff-lite + ELF loader), a loader that puts the
  titles in `/data/homebrew` on the home screen (ours: ShadowMountPlus) and an FTP server payload (port 2121). The Payload Manager (port 8084) is only for the test tools.
- Your own disc image of Monster Hunter Freedom Unite: Europe (`ULES01213`) or North America (`ULUS10391`),
  version 1.01, as a plain `.iso`: not compressed (CSO, ZSO), not patched (no translation).
- A Mac with Docker, git, curl and python3 (Linux should work and is not tested, nor is Windows with WSL2), about 30 GB of free disk and 8 GB of memory for Docker. The first build downloads
  the build tools; after that it took about 35 minutes on our Apple Silicon Mac.

## Build

**Before you start.** This kit does not jailbreak your console. The jailbreak, the FTP payload and the title loader must already
run; after a restart of the PS5, start them again first.

**Windows** (not tested): use WSL2 (Ubuntu) with Docker Desktop's WSL integration on. Clone inside Linux (`cd ~`), not under `/mnt/c`.
Your image may stay on C: `/mnt/c/Users/<you>/game.iso`.

```sh
toolchain/make-app.sh <your image.iso>
```

It makes the build images, fetches the dependencies at their pinned versions (`toolchain/THIRD_PARTY.md`), builds the
graphics driver, prepares and recompiles the game from your disc and packs the app. Nothing is uploaded. An interrupted
run goes on where it stopped; each step's output is in `build/log/make-<step>.log`; a step may be quiet for 20 minutes. If a compiler is "killed", Docker has
too little memory: `JOBS=2 toolchain/make-app.sh ...`.

**The app holds code made from your disc. Keep it to yourself**: share this kit, never the app, the image or anything
under `mhforever/user_data/`, `build/` or `ps5/game/build*`.

## Install

Copy `tools/local.env.example` to `tools/local.env` and put your console's address in (PS5: Settings > Network > View Connection
Status; both must be in the same network). Then run the two
commands `make-app.sh` printed at its end:

```sh
ps5/tools/push-game.sh ULUS10391 <image.iso> build/player/games/ULUS10391/executable.elf   # your files, to /data/mhforever/games/
MHF_DISC=ULUS10391 ps5/tools/deploy.sh ps5/game                                           # the app, to /data/homebrew/
```

Both check every file's size on the console. The title shows up on the home screen after the
loader's next scan; start it there. Not there? Start the loader again.

**Update.** Close the game, then `git pull`, `toolchain/make-app.sh <your image.iso>` and the `deploy.sh` command it prints. Only what
changed is built again. Saves and settings stay: they are in `/data/mhforever/`, not in the app.

**Remove.** Over FTP delete `/data/homebrew/PPSA20011/`. Your game files and **saves** are in `/data/mhforever/`: copy `memstick/` and
`users/` first if you want to keep them. On the computer delete this folder (Linux: `sudo rm -rf`, Docker's files belong to root) and
run `docker rmi mhforever-ps5-build:3 mhforever-ps5-base:b0`.

## For developers

`toolchain/b.sh` runs the single steps (`base`, `image`, `radv`, `pc`, `pc-test`, `ps5-pc-check`, `title game`; its first
lines say what each does). Before a PS5 build, the PC side must be green: `toolchain/b.sh pc && toolchain/b.sh pc-test`
and `toolchain/b.sh ps5-pc-check`. `MHF_DISC=ULES01213 toolchain/b.sh title game` builds one release again.

## Files on the console

| Path | What |
|---|---|
| `/data/mhforever/games/<DISC_ID>/` | `image.iso` and `executable.elf` (yours) |
| `/data/mhforever/memstick/` | the saves of the player who starts the game |
| `/data/mhforever/users/user-<id>/memstick/` | the saves of every other PS5 user who joins |
| `/data/mhforever/game_controls.txt` | what you changed in the in-game menu (bindings, volumes, camera, ...), read at every start; delete it for the defaults |
| `/data/mhforever/textures/<disc>/` | optional texture pack for that release (e.g. `textures/ULUS10391/` with its `textures.ini`, as in PPSSPP); the menu's Video tab turns it off and on, renaming the folder leaves it out |
| `/data/mhforever/args.txt` | extra arguments, one per line (`--scale 8`, `--fps 60`, `--software`, ...); they come after the menu's settings and win |
| `/data/mhforever/log_host.txt` | optional: an IPv4 address the game also sends its log to over UDP (port 9930); `ps5/tools/ps5run.py` writes it |
| `/data/mhforever/game.log` | the last run's log (the one before: `game.log.1`) |

## Playing together (split screen)

- The user who starts the game is player 1. Any other signed-in PS5 user (guests too) joins with Cross: the first time,
  choose a new hunter or a copy of another player's save. The screen splits as players come and go (1 full, 2 above
  each other, 3 and 4 in quarters).
- Players 2 to 4 leave with "Leave split screen" in the in-game menu (touchpad). A controller that is switched off keeps
  its seat; the same user gets it back. Signing a user out frees the seat after about 3 seconds (not player 1's).
- Background music plays once, player 1's first; what a player sets off (voices, effects, the cooking music) is always heard. The players meet in the gathering hall over a local
  ad hoc network inside the program.
- Every player gets 120 pictures per second with 4 players at 30 game frames per second. 60 per player can be chosen in
  the in-game menu.

## Diagnosis

- `[perf]` lines every 5 s: game frames per second and the drawing thread's load; `[hitch]` lines: a game frame of more
  than 100 ms, with the player (`p2`) and how much of it the game computed; `[ps5host] audio gap`: missing sound.
- With `log_host.txt` the game also sends its log over UDP (`ps5/tools/logrecv.py 9930`); no address is built in.
  `ps5/tools/ps5run.py` starts a run with arguments, scripted input and a profile (`MHF_PROFILE=1`) without touching
  the console.
