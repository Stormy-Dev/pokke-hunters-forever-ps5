# Pokke Hunters Forever: an unofficial offshoot of MHForever for the PS5

An unofficial port of [MHForever](https://github.com/Mango77x/MHForever) (GPL-3) to a jailbroken PS5 as a native
homebrew title. It is not MHForever's own build: report problems here, not to MHForever. No game data and no game code is in this
repository or in the app: you put your own disc image on the console, and the app translates the game there, once.

Status: Monster Hunter Freedom Unite (US `ULUS10391` and EU `ULES01213`, one app for both), Vulkan renderer at 4K with frame
interpolation to 120 pictures per second, split screen for up to four players on one console.

## What you need

- A PS5 with a working jailbreak (tested: PS5 Digital, firmware 13.60, kstuff-lite + ELF loader), a loader that puts the
  titles in `/data/homebrew` on the home screen (ours: ShadowMountPlus; for USB drives and an M.2, 1.7beta4 or newer) and an FTP server payload (port 2121).
  The Payload Manager (port 8084) is only for the test tools.
- Your own disc image of Monster Hunter Freedom Unite: Europe (`ULES01213`) or North America (`ULUS10391`),
  version 1.01, as a plain `.iso`: not compressed (CSO, ZSO), not patched (no translation).
- To build the app: a Mac with Docker, git, curl and python3 (Linux should work and is not tested, nor is Windows with WSL2), about 30 GB of
  free disk and 8 GB of memory for Docker. The first build downloads the build tools and takes a while.

This kit does not jailbreak your console. The jailbreak, the FTP payload and the title loader must already run; after a restart of the
PS5, start them again first.

## Build the app

```sh
toolchain/make-app.sh
```

It makes the build images, fetches the dependencies at their pinned versions (`toolchain/THIRD_PARTY.md`), builds the
graphics driver and packs the app. It needs no disc image, and nothing is uploaded. An interrupted
run goes on where it stopped; each step's output is in `build/log/make-<step>.log`; a step may be quiet for 20 minutes. If a compiler is "killed", Docker has
too little memory: `JOBS=2 toolchain/make-app.sh`.

**Windows** (not tested): use WSL2 (Ubuntu) with Docker Desktop's WSL integration on. Clone inside Linux (`cd ~`), not under `/mnt/c`.

## Install

1. **The app.** Copy `tools/local.env.example` to `tools/local.env` and put your console's address in (PS5: Settings > Network > View
   Connection Status; both must be in the same network). Then:

   ```sh
   MHF_MODULE=1 ps5/tools/deploy.sh ps5/game      # to /data/homebrew/
   ```

2. **Your disc image.** Put the `.iso` on the console, under any name, in one of these ways:
   - `ps5/tools/push-game.sh <your image.iso>`
   - any FTP program, to `/data/mhforever/games/`
   - a USB drive: the app finds the image there and offers to copy it to the console.

   A texture pack (optional) goes in the same places, as a folder or a ZIP file: the app finds it and asks whether to use it.
   Without one the app offers to sharpen the disc's own textures, once, on the console itself (with the network PBRify; about 2 minutes and 0.4 GB).
   It can be done while you play, and stopped at any time: what is done is kept. The result is made from your disc and stays on your console: do not share it.
3. **Start it** from the home screen (it shows up after the loader's next scan; if not, start the loader again). The first
   start checks the disc and translates the game, about 12 seconds on our PS5, with a screen that says what it does, in the console's language
   (English, German, French, Spanish, Italian, Portuguese, Dutch, Polish or Russian; English for any other). Later starts go straight into the game.

If something is missing or wrong with the image, the screen says what, and goes on by itself once it is there.
With both discs on the console it asks which one to play; hold L1 at the start to choose again.

The app has its own icon on the home screen. With a texture pack that has the pictures for it (the background of the
menus and the title screen), the setup also offers "Use the original game icon": the app then makes the tile's icon from your pack. To
change that later hold L1 at the start. Without the pack the tile has the app's own icon again.

**Yours alone.** The app may be shared under the GPL-3. What it makes on your console (`/data/mhforever/games/`) comes from your disc, like the image itself:
keep it to yourself.

**Update.** Close the game, then `git pull`, `toolchain/make-app.sh` and the `deploy.sh` command it prints. Only what
changed is built again. Saves and settings stay: they are in `/data/mhforever/`, not in the app. After some updates the first start translates the game once more.
Coming from the kit of 27 December 2026, which built the app from your image: do the same; your image on the console is found where it is.

**Remove.** Over FTP delete `/data/homebrew/PPSA20011/`. Your game files and **saves** are in `/data/mhforever/`: copy `memstick/` and
`users/` first if you want to keep them. On the computer delete this folder (Linux: `sudo rm -rf`, Docker's files belong to root) and
run `docker rmi mhforever-ps5-build:3 mhforever-ps5-base:b0`.

## For developers

`toolchain/b.sh` runs the single steps (`base`, `image`, `radv`, `pc`, `pc-test`, `ps5-pc-check`, `title game`; its first
lines say what each does). Before a PS5 build, the PC side must be green: `toolchain/b.sh pc && toolchain/b.sh pc-test`
and `toolchain/b.sh ps5-pc-check`. `MHF_MODULE=1 toolchain/b.sh title game` builds the app again.

**The translated game** is `games/<DISC_ID>/mhfu-<DISC_ID>.code`. When that file is damaged, of another version of the app or from a disc with other code it is
made again; after two starts that ended within 20 seconds the app asks whether to. Saves are never touched by this.
With `MHF_CMAKE_ARGS=-DMHF_PS5_DEV_MODULE=ON` as well (for development only) the code comes from a game module made on a PC instead:
`toolchain/make-app.sh --module <your image.iso>` makes it, without the graphics driver and the app, and prints the two commands that
copy your files. It must fit the app and the `executable.elf` it was made from; the log says so if it does not. It is made from your disc: keep it to
yourself.

## Files on the console

| Path | What |
|---|---|
| your disc image | an `.iso` with any name, in `/data/mhforever/games/` or anywhere sensible on the console or a drive; the app finds it, and offers to copy it from a USB drive |
| `/data/mhforever/games/<DISC_ID>/` | what the app makes from it (`executable.elf`, `mhfu-<DISC_ID>.code`, and `starts.txt` while a start has not proven good), and an image it copied from USB; for a development build without recompiled code also `mhfu-<DISC_ID>.so` |
| `/data/mhforever/games/<DISC_ID>/sharpened-3.zip` | the disc's own textures, sharpened on the console, if you chose that (`.part` while it is being made); delete it to have it made again |
| `/data/mhforever/setup.txt` | the disc image and texture pack used last, and which icon the tile has; delete it to have the app look for everything again |
| `/data/mhforever/original-icon.png`, `original-icon.txt` | the icon made from your texture pack, and what it was made from; made again when the pack changes |
| `/data/mhforever/disc.txt` | only with both discs there: the one to start, `US` or `EU`. The app asks once and writes it; hold L1 at the start to choose again |
| `/data/mhforever/memstick/` | the saves of the player who starts the game |
| `/data/mhforever/users/user-<id>/memstick/` | the saves of every other PS5 user who joins |
| `/data/mhforever/game_controls.txt` | what you changed in the in-game menu (bindings, volumes, picture, camera, ...), read at every start; delete it for the defaults |
| `/data/mhforever/textures/<disc>/` | optional texture pack for that release (e.g. `textures/ULUS10391/` with its `textures.ini`, as in PPSSPP). A pack elsewhere is found too, as a folder or as a ZIP file (without a password; it need not be unpacked), and the app asks whether to use it; the menu's Texture pack section turns it off and on, and chooses between it and the textures sharpened from the disc; when those are not made yet, it offers to make them while you play or at the next start |
| `/data/mhforever/args.txt` | extra arguments, one per line (`--scale 8`, `--fps 60`, `--software`, ...); they come after the menu's settings and win |
| `/data/mhforever/log_host.txt` | optional: an IPv4 address the game also sends its log to over UDP (port 9930); `ps5/tools/ps5run.py` writes it |
| `/data/mhforever/game.log` | the last run's log (the one before: `game.log.1`) |

## Modern or classic picture

In the in-game menu (right side of the touchpad), **Video** starts with **Graphics preset**: **Enhanced** (the default: 4K, 120 pictures
per second, widescreen, shadows, every effect and your texture pack), **Classic HD** (the original look, sharp and smooth) or **Original**
(as on the PSP). Every setting below can still be changed on its own; the preset then says **Custom**. The choice stays for the next start.

## HDR

On a TV that takes HDR, fires and effects can be shown brighter than white. It is off unless you turn it on: in the setup, which asks once
(again with L1 held at the start), or in the menu under **Video** > **HDR**, then from the next start on. The first time the game is
shown in HDR a page opens with a test picture for each of three settings: the peak (600 nits unless changed), the picture's white (203)
and the glow of effects (400). It is in the menu under **Video** > **HDR brightness** as well. Without HDR nothing changes.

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
