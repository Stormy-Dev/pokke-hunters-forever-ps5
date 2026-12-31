# 05 — PSP runtime and HLE

The runtime replaces the PSP firmware. It is implemented **library by library, as the game imports them**.

## 1. Measured imports of FU EU (ULES01213 1.01)

Measured on 2026-10-16 with PSPRecomp's analyzer on the decrypted EBOOT: **272 functions from 34 libraries**.
(Library names and counts are interoperability data; the full NID list lives in `research/` until the NID database exists.)

| Priority | Library | Functions | Purpose / notes |
|---|---|---|---|
| P0 | `ThreadManForUser` | 37 | Threads, semaphores, event flags, mutexes, mailboxes, alarms, delays, callbacks. Core; see §2 |
| P0 | `SysMemUserForUser` | 6 | Memory allocation, SDK version |
| P0 | `ModuleMgrForUser` | 7 | Module load/start (also relevant to overlays) |
| P0 | `IoFileMgrForUser` | 10 | Files: `disc0:`, `umd0:`, `ms0:` (saves), async reads |
| P0 | `sceDisplay` | 2 | Framebuffer, vblank — the 60 Hz master clock |
| P0 | `sceGe_user` | 9 | List enqueue/sync, signal callbacks → `platforms/psp/gpu` |
| P0 | `sceCtrl` | 3 | Controller → `core/input` |
| P0 | `UtilsForUser` | 8 | Cache ops, time, MT19937 |
| P0 | `Kernel_Library` | 2 | Interrupt enable/disable, etc. |
| P0 | `InterruptManager` | 3 | Interrupt handlers (vblank) |
| P0 | `LoadExecForUser` | 2 | Exit game, exit callback |
| P0 | `StdioForUser` | 3 | Stdout/stderr (debug output) |
| P0 | `sceSuspendForUser` | 3 | Power lock, volatile memory |
| P0 | `sceDmac` | 1 | DMA memcpy |
| P0 | `sceUmdUser` | 3 | UMD present/activate — trivial stubs |
| P1 | `sceAudio` | 7 | PCM output |
| P1 | `sceSasCore` | 14 | Voice mixer; see `03-psp-platform.md` §5 |
| P1 | `sceAtrac3plus` | 10 | Music; external decoder |
| P1 | `sceUtility` | 19 | Savedata dialog, message/OSK dialogs, net config, system params (language) → our own UI |
| P1 | `sceImpose` | 1 | System language/button assignment |
| P1 | `scePower` | 1 | CPU clock / battery |
| P1 | `sceRtc` | 1 | Real-time clock |
| P1 | `sceLibFont` | 9 | **The game uses system fonts.** We cannot ship Sony's PGF fonts: implement `sceLibFont` over free fonts (e.g. Noto Sans/Noto Sans JP) with metrics close enough. Risky area for text layout `[VERIFY which fonts/styles the game requests]` |
| P2 | `sceMpeg` | 24 | Intro/cutscene videos (played with FFmpeg's H.264 + ATRAC3+ decoders, docs/02-architecture.md) |
| P2 | `sceNetAdhoc` | 15 | Multiplayer data (PDP/PTP); `08-multiplayer.md` |
| P2 | `sceNetAdhocctl` | 8 | Multiplayer groups/rooms |
| P2 | `sceNetAdhocDiscover` | 5 | Ad-hoc discovery |
| P2 | `sceWlanDrv` | 2 | Wi-Fi switch state, MAC |
| P2 | `sceNet` | 4 | Network init |
| P3 | `sceHttp` | 28 | **Infrastructure mode**: downloading event quests and bonuses from Capcom's long-gone servers (`06` §9) |
| P3 | `sceNetInet` | 16 | Sockets for infrastructure mode |
| P3 | `sceNetApctl` | 6 | Access point connection |
| P3 | `sceSsl` | 2 | HTTPS |
| P3 | `sceOpenPSID` | 1 | Console ID (used for multiplayer/save identity?) — return a stable per-install ID |

Infrastructure (P3): initially return "no connection". Later option: serve event quests the player already owns from local files
(a "local download server"), never hosting Capcom content ourselves.

Every unimplemented function must: log the NID and arguments the first time, return a reasonable error and not abort (except in
strict development mode).

## 2. Threads and scheduling

**Implemented (2026-10-16, `platforms/psp/runtime/src/kernel.cpp`)**: option 2, one host **fiber** per PSP thread
(Windows fibers / `ucontext`), the scheduler on the host thread's own fiber. Recompiled code keeps using the native stack of
the fiber, so no generated code has to know about threads. Each stack reserves 16 MB, takes memory as it grows and ends in a
guard page, so an overflow stops the program there instead of writing over another thread's stack. The log names a thread
whose native stack passes each megabyte (`[kernel] thread '...' uses ... KB of native stack`; `MHF_STACK_LOG=<KB>` for a smaller
step): the PSP thread's own stack does not show it. Semantics:
- strict priority (lower value first), FIFO among equal priorities; a thread runs until it blocks, yields, exits or a
  higher-priority thread becomes ready (checked after every HLE call that wakes threads or changes priorities); a preempted
  thread resumes first among its priority;
- timed waits use the host monotonic clock; remaining time is written back to the guest's timeout word;
- a thread whose entry function returns exits with `$v0` (dormant, restartable);
- new stacks are filled with `0xFF`, the top 0x100 bytes are reserved (`$k0`), start arguments are copied below it.

Implemented objects: threads (create/start/exit/terminate/delete/wait-end/sleep/wakeup/priority/refer), semaphores, event
flags (AND/OR, clear, multi-wait attribute), lightweight mutexes (work area in guest memory), callbacks (created, notified
and run at CB waits). Covered by `homebrew/threadtest`.

Option 1 (one OS thread per guest thread with a global token) was the earlier recommendation; fibers were chosen because they
are deterministic, cheap and avoid OS scheduling jitter. The scheduler stays behind `Kernel` if this ever needs revisiting.

## 3. Time

- Virtual clock at 222 or 333 MHz per `scePowerSetClockFrequency`; `sceKernelGetSystemTimeLow` in real microseconds.
- Vblank at 59.94 Hz as master signal. The game flips at 30 fps (measured on the owner's disc); higher rates come from
  renderer-side frame interpolation (§6), not from the game logic (`06-mhfu-module.md` §9).

## 4. File system

**Implemented so far**: `IoFileMgrForUser` and `StdioForUser` over host folders (`ms0:`, `disc0:`/`umd0:`, `host0:`), with
path normalization that cannot escape the device root; asynchronous calls complete immediately and keep their result for
`sceIoWaitAsync`/`sceIoPollAsync`; `disc0:` is served straight from the player's ISO. When reading it fails, the file is opened
again (a drive that was away in rest mode); if it is not back within 5 seconds the program says so and ends with exit code 74
(`kExitDiscGone`), after a save being written is done. Only the thread that reads waits meanwhile.

- `disc0:/PSP_GAME/...` → read directly from the player's ISO through the ISO9660 reader.
- Sector reads (`umd0:` / LBA): use the LBA manifest built when indexing.
- `ms0:/PSP/SAVEDATA/<GAMEID><SLOT>/` → the user data folder (`07-launcher-ux.md` §7).
- PSP saves are encrypted by `sceUtility` with the game's own key; we read and write that format (§5d), so saves
  are interchangeable with PPSSPP.

## 5. Overlay manager

See `04-recompiler.md` §4. Hooks the game's overlay loader, tracks which overlay occupies each region, and routes indirect calls.

**Implemented**: `Runtime::add_overlay` / `activate_overlay` / lookup by region (`runtime.cpp`). Generated code calls
`find_hook("<canonical name>")` on entry to hooked functions; the game host registers the hook
(`games/mhfu/host/main.cpp`, `mh_overlay_prepare` reads the overlay id from the image header and activates it).

## 5b. Interrupts and timers

The vblank interrupt (30) and virtual timers are delivered by the scheduler between thread switches: handlers run in
interrupt context (no current thread, their own guest stack in the kernel partition) and must not block — a blocking call
there returns `SCE_KERNEL_ERROR_ILLEGAL_CONTEXT`. GE signal/finish callbacks use the same path.

## 5c. First-pass HLE (to be replaced)

To get past boot, several libraries are deliberately minimal and log once that they are simplified (`sceSasCore` and
`sceAtrac3plus` are real since 2026-10-17, §5g; the `sceUtility` dialogs since 2026-10-18, §5h; `sceMpeg` since
2026-10-23, §5i): modules load as HLE stubs. Audio output paces itself in
real time per channel, which keeps game timing realistic. The memory stick is always inserted: registering an
insert/eject callback (`sceIoDevctl` 0x02415821) notifies it at once with "inserted", as the system does.

## 5g. Audio (`hle_sas.cpp`, `hle_media.cpp`)

- **sceSasCore** (2026-10-17): real voice mixer. VAG (PSP ADPCM) voices with the five SPU predictors and block
  flags (7 = end, 6 = loop start, 3 = loop end when the voice was set to loop), pitch with linear interpolation
  (0x1000 = 44.1 kHz), SPU-style "simple ADSR" envelopes (linear, bent and exponential curves; rate encoding as
  documented for the SPU and cross-checked against PPSSPP), per-voice left/right volumes (0x1000 = unity), end flags.
  Not yet: reverb (effect sends are dropped), PCM/noise/ATRAC voices.
- **sceAudio**: each output call queues its block for the host mixer. Pacing keeps the stream at real-time rate:
  the game may be up to 20 ms ahead, catches up after short stalls and restarts after pauses over 100 ms. The host
  mixer jitter-buffers every channel (consumed once it holds two blocks, paused when it runs dry) so blocks of
  different sizes (256-frame voice mixer grains, 2048-frame music frames) never click.
- **sceAtrac3plus** (`hle_atrac.cpp`, 2026-10-24): real decoding with FFmpeg's ATRAC3/ATRAC3+ decoders
  (`libavcodec`, shared build of `cmake/ffmpeg.cmake`). The RIFF header gives codec, channels, frame size, the "fact" end
  sample and encoder offset, and the "smpl" loop. The game's timeline starts after the decoder delay (0x170 samples
  for ATRAC3+, 0x45 for ATRAC3) plus the "fact" offset; DecodeData returns one frame (2048 / 1024 samples) of stereo,
  shorter at a loop end or the track end; loops honour SetLoopNum (-1 = forever). Seeks restart the decoder one frame
  early to prime the transform overlap. Only whole files in memory are supported (FU never calls AddStreamData).
  Verified on FU's menu/village music (ATRAC3, 132 kb/s): identical to the standalone decoder and to system FFmpeg up
  to polarity. FU plays its music on its own sceAudio channel and fades it with the output volumes.
- Debugging: `MHF_AUDIO_DUMP=<file>` writes the mixed output as raw 16-bit stereo 44.1 kHz.

## 5h. System dialogs (`hle_utility.cpp`, `frontend/dialog_overlay.cpp`)

**Implemented (2026-10-18)**. On the original system the message, on-screen keyboard (OSK) and savedata dialogs are
drawn by the system over the game while the game keeps calling `*Update` every frame. Here each dialog is a state
machine in the runtime: `*InitStart` reads the request, `*Update` feeds it the player's input, and the status moves
INIT (1) → RUNNING (2) → FINISHED (3) once the player answers, then SHUTDOWN (4) → NONE (0) after `*ShutdownStart`.
The frontend draws `current_dialog()` (`mhf/psp/dialog.hpp`) in the launcher's style (dimmed game, rounded dark panel,
amber accent, Liberation Sans) and feeds keys/text back with `dialog_key()`/`dialog_text()`.

- **Input**: the controller state (edge-triggered, held directions repeat after 400 ms every 90 ms, the left stick
  counts as the d-pad): Cross confirms, Circle backs out, Square deletes, Triangle types a space, Start finishes the
  keyboard. A physical keyboard types directly (ASCII; the game's name fields are ASCII), Enter = done/confirm,
  Esc = cancel, Backspace, arrows. While the keyboard is open SDL text input is on and the keyboard stops acting as a
  gamepad.
- **Message** (`pspUtilityMsgDialogParams`): mode 0x34 (0 = error code at 0x38, 1 = UTF-8 text at 0x3C), options 0x23C
  (0x10 yes/no, 0x20 OK, 0x80 no back button, 0x100 default "No"); the answer goes to 0x240 (1 = yes/OK, 2 = no,
  3 = back).
- **OSK**: field count 0x30, fields 0x34 (0x34 bytes each: description +28, initial text +32, capacity +36, output
  +40, result +44 = 0 unchanged / 1 cancelled / 2 changed, limit +48). Fields are edited one after another; an empty
  field starts with `osk_default_text` (the launcher passes the player's pseudonym with `--name`). Cancel writes back
  the initial text.
- **Savedata**: `savedata_plan()` in `hle_savedata.cpp` says what to show. Auto load/save run at once with a corner
  toast; Load/Save/Delete ask for confirmation first (the request only runs after "Yes"; "No" or back sets the common
  result 0x1C to 1 = cancelled); list modes show the slots (titles/details/dates read from each slot's `PARAM.SFO`)
  and run on the slot the player picks (`execute_savedata(..., chosen)`), with a short "Saving..." progress view.
  Requests with nothing to ask (sizes, listings, nothing to load) answer without UI. Freedom Unite draws its own slot
  menus and uses autosave/autoload, so in practice it shows toasts.
- **Drawing**: CPU raster (`DialogOverlay`, stb_truetype) into premultiplied RGBA on a worker thread whenever the view
  changes (about 30 ms at 4x), so the emulation never waits for it. The OpenGL backend composites it over the
  letterboxed game with a 150 ms fade-in (1920x1088 image); the software path blends it into the 480x272 frame.
- `RuntimeOptions::interactive_dialogs` is on only in a window (`--auto-dialogs` turns it off); headless runs and tests
  keep the old automatic answers ("yes" / OK / "back", the default text, the game's own slot).
- Network configuration (`sceUtilityNetconf*`): a request to join an ad hoc group waits for the control library to be in it and
  reports failure after 15 s (or at once without a server); the other requests report success at once (§5i).

## 5i. Ad hoc networking (`hle_net.cpp`, `hle_net_sockets.cpp`, `adhocctl.*`, `adhoc_sockets.*`, `adhoc_link_aemu.*`)

Online play for the PSP's ad hoc mode over the PSP community's ad hoc servers (`08-multiplayer.md` §1.2). Off unless a server is
set (`--adhoc-server host[:port]` or `MHF_ADHOC_SERVER`): nothing is contacted before the game first uses the ad hoc libraries.
`MHF_TRACE_ADHOC=1` logs the calls and, once a second, how many datagrams the game sent and read; `=2` also dumps the start of
every datagram. `--adhoc-nick` and `--adhoc-mac` set the name and the virtual MAC other players see
(a MAC made from the nickname when not given).

- `sceNet`, `sceWlanDrv`, `sceNetApctl`, `sceNetInet`: a console with no internet; the MAC calls answer with the virtual MAC.
- `sceNetAdhocctl` (init, term, handlers, scan, scan info, peer list, disconnect) is `Adhocctl`, a state machine with no guest
  and no network in it (tested with a fake server). Handlers are called from the kernel's poller through
  `call_from_interrupt`. `AemuLink` talks to the server (the vendored aemu client, TCP 27312) on a thread of its own.
- `sceNetAdhocDiscover` is a stub that finds nobody, as in PPSSPP.
- What Freedom Unite sends in the Gathering Hall (measured with the dump, 2026-10-24, one datagram type per size, all broadcast on
  port 10000): 186 bytes every 16 vblanks (267 ms), 24 bytes every 16 vblanks, and 74 bytes every 40 vblanks (667 ms), which is
  the one that carries the hunter's position and name. The intervals are counts of vblanks, the same on every run and
  whether the hunter moves or not, so a remote hunter's path reaches the other game as one point every two thirds of a
  second. The relay itself delivered 300 of 300 test datagrams at 30 per second with a median delay of 16 ms. PPSSPP 1.20.4 in the same
  room shows the same stepped movement, so it is how the game itself behaves.
- Interoperability with PPSSPP (verified 2026-10-24, our game and PPSSPP 1.20.4 in the same room of a local reference server): they
  see each other in the Gathering Hall. PPSSPP only uses a server's relay when the server is in its published list; for any other
  address (a local test server, a private one) its "Try to use the packet relay of the server" setting must be set to always on,
  and it can only be changed with no game loaded. In "Automatic" it falls back to direct P2P and the two never meet.
- Sockets: `Sockets` is the interface the HLE uses; `AemuSockets` uses the relay of the same server (the next port up, 27313): PDP datagrams (up to 10 KiB) and PTP
  streams. Logging a socket in to the relay and pairing a PTP connection take time, so they run on short-lived threads and
  the calls say "would block" meanwhile; the HLE waits the way the PSP's calls do (the guest thread sleeps in 1 ms steps, the
  others keep running) until the call's own timeout. Ports go on the wire plus 10000, as in PPSSPP, so both meet.
- The game does not use GameMode or Matching; it joins its group through the network configuration dialog.
- Local play (`adhoc_link_local.*`, `adhoc_sockets_local.*`): with `RuntimeOptions::adhoc_local` set, `LocalLink` and
  `LocalSockets` take the place of `AemuLink` and `AemuSockets`, over a network shared by the runtimes of one program
  (`08-multiplayer.md` §1.7). Test: `psp_adhoc_local` (the link, the sockets, and two runtimes on threads of their own).
- Tests: `psp_adhocctl` (no network); `psp_adhocctl_server` (two players against a real server, including datagrams and a
  stream) runs when `MHF_ADHOC_TEST_SERVER` names one, for example the reference server of aemu_postoffice built from
  source. The aemu client allows one session to be created at a time, so the test starts its players one after the other.
  With `MHF_ADHOC_TEST_KEEPALIVE=1` it also stays idle for 45 s to prove the pings keep the connection. Note for a reference
  server run in WSL2: libstdc++'s `high_resolution_clock` is the wall clock, which WSL2 steps when it syncs with Windows, and the
  server then drops every client at once; build it with `steady_clock` for local tests.

## 5i. Movies (`hle_mpeg.cpp`, `media/`)

**Implemented (2026-10-23)**. The pre-rendered movies (intro, gallery) are Sony PSMF files: an MPEG-2 program stream of
2048-byte packs (`00 00 01 BA`) carrying H.264 pictures on stream `0xE0` and ATRAC3+ sound on private stream 1 (`0xBD`),
both with PES timestamps. Inside the game's disc they are regions of `DATA.BIN`, which is the only file the game opens.

- `media/psmf_demuxer` splits the packs into access units: pictures are delimited by the H.264 access unit delimiter
  (`00 00 01 09`), a picture is complete when the next one starts (or the stream ends); sound frames are found by their
  `0x0FD0` header and decoded without it. Timestamps come from the PES headers, and are extrapolated at the stream's
  frame rate when absent.
- Pictures are decoded by **FFmpeg's libavcodec** (H.264, one thread). Access units the decoder defers while it is still
  resolving references are queued and handed over on the next call, and nothing moves the pictures out early: the
  low-delay flag makes H.264 produce pictures before their references are finished and smears the rest of the movie, so
  it is never set. `MHF_FFMPEG` is mandatory: bundled (static on macOS/Linux, the default) or system (pkg-config);
  there is no build without it, because the movies and the music both need it.
- Sound is decoded by the same libavcodec build (its ATRAC3+ decoder), exactly like `sceAtrac3plus`.
- The ring buffer is the game's own memory: `sceMpegRingbufferPut` calls the game's read callback from inside the HLE
  (on the calling thread, with a copy of its registers), so the file is read by the game's own code exactly as on the
  PSP. Packs leave the ring as they are demultiplexed.
- `sceMpegAvcDecode` hands the game finished 32-bit pixels, not YCbCr: the PSP library converts with the default decode
  mode, and FU imports neither `sceMpegAvcDecodeMode` nor any CSC function. Each row is `frameWidth * 4` bytes (R, G, B, A
  in memory) and **opaque**: FU blends the frame over the black screen it clears, so a zero alpha leaves it invisible.
- Not implemented: `sceMpegAvcDecodeMode` and the YCbCr path (`AvcDecodeYCbCr`, `AvcInitYCbCr`, `QueryYCbCrSize`),
  `sceMpegAvcDecodeDetail`, `sceMpegbase`, PCM streams and seeking. FU imports none of them.
- Verified: the intro of FU EU decodes 480x272 at 29.97 Hz with its ATRAC3+ sound, from the first frame to the end.

## 5d. Savedata (`hle_savedata.cpp`)

**Implemented (2026-10-16)**: every `sceUtilitySavedata` mode (load/save/list/delete, sizes, list, files, the
multi-call read/write/erase modes, get size); the dialogs around it are §5h. A save is the folder
`<memstick>/PSP/SAVEDATA/<gameName><saveName>/` holding the game's data file exactly as the game handed it over, a
`PARAM.SFO` (titles and detail shown in lists, read back into `sfoParam` on load) and any icon/picture/sound the game
provides. Writes go through a temporary file and a rename, so a crash never leaves half a save. A save name of `<>`
means "none" (the folder is the game name alone). Where the system would show a list for the player, the slot is chosen
from the game's list and focus hint (newest existing save for loads, first empty slot for new saves) and written back to
`saveName`. Parameter offsets were checked with `offsetof()` against the pspsdk header (structure size 0x600).
The memory stick reports 1 GiB free (32 KiB clusters). Get size (mode 22) answers, besides the free space, how much space
is still missing beyond it (`neededKB`, and `overwriteKB` over the save already there): 0 when the files fit. Freedom
Unite's data install (183 files, about 580 MB) reads anything else as "not enough free space"; until 2026-11-22 the total
size went there and the install always stopped.

**The data install without making it** (`RuntimeOptions::data_install_from_disc`, `runtime/src/data_install.hpp`; off by default).
The files of Freedom Unite's data install are pieces of `DATA.BIN` as they lie on the disc: all of its 6657 files except 318 (the
code overlays among them), one after another in whole blocks, in files of at most 0x370000 bytes. Which ones the game knows from
a table in its executable, the SHA-1 of each file unscrambled and zeros for those left out; the runtime finds the table by the
digests of a few small files. With the option, opening `<disc id>DAT\00000012` on the memory stick reads those pieces from the
image, the list of the folder's files (mode 12) names all 183 and the three files of the system that the game asks for, and requests
that would write or delete there succeed without doing anything. An install the player made is not read and not touched. An unknown
disc leaves everything to the memory stick; one that cannot be read for the moment is asked again later. The game compares every
file it reads from the install with its table. On a changed disc image one can differ: the game says so, turns its option off and
reads from the disc. The runtime then compares the file it gave last itself, and has the option left off until the next start. While mods are on there is no data install, as before (`23-mods.md`).
While the disc stands in for it, the game's menu has no DATA INSTALL (`06` §9).

**Save encryption (2026-10-22).** The original system encrypts the data file with a 16-byte key that the game passes in the
request (offset 0x5DC of `SceUtilitySavedataParam`; one key per version of the game: the European and American releases
differ), and keeps AES-CMAC hashes of it in `PARAM.SFO` (`SAVEDATA_FILE_LIST` for the file, `SAVEDATA_PARAMS` for the rest).
`third_party/pokke_save_crypto` (pokke's, MIT, with its author's permission) implements the scheme (modes 1, 3 and 5; the
console-bound 2, 4 and 6 need a PSP's fuse keys and are not supported).
- **Loading**: if the `PARAM.SFO` marks the data file as encrypted, the data is decrypted with the game's key and
  checked against the stored hash. Verified against a European save made by PPSSPP: the hash comes out of the key the
  game passes. A file whose hash does not match still loads, as in PPSSPP (0.14.1; before, `0x80110306`, "data
  broken"). Save editors, such as the tools that add event quests to a Freedom Unite save, write the data file again
  and leave the old hash. The game's own checks judge what it holds: a damaged copy of a Freedom Unite save makes the
  game say "Game data is corrupted." and start a new character, leaving the file as it was. The folder as it was is
  copied once to `.previous/<folder>.unverified`. Only a file too short to decrypt is still refused.
- **Saving**: a whole save in one call (how the game saves) is encrypted in mode 5 with the game's key, read back and
  checked before it is written (if it does not read back, it is written plain), and `PARAM.SFO` gets the hashes. The
  previous generation of the data file and `PARAM.SFO` is kept in `<SAVEDATA>/.previous/<folder>/`. A plain file written into
  a folder that was encrypted clears the encryption fields of its `PARAM.SFO`.
- `MHF_SAVE_ENCRYPTION=0` writes plain saves; `MHF_SAVEDATA_LOG=1` prints the request words around the key.
- The launcher imports saves (Game settings, Saves) by copying folders; it never needs the key.
- Not supported: the console-bound modes, saves of another version of the game (their key differs and is only known to
  that version's executable; the European program cannot read an American save, nor the American one a European save), and writing a save a real PSP accepts
  (the one PARAM.SFO hash that needs a console's fuse keys is filled with `0x01` bytes, as PC tools do; PPSSPP accepts it).

`platforms/psp/tests/test_hle_savedata.cpp` covers the round trips on a Runtime without a program, and
`homebrew/savetest` the game-side calls.

## 5e. Fonts (`hle_font.cpp`)

**Implemented (2026-10-16)**: `sceLibFont` over one free font, Liberation Sans (SIL OFL 1.1, `third_party/fonts`),
rasterized with stb_truetype (`third_party/stb`). It is the only installed font and is rasterized at the size of the
original Latin font (10.125 points at 128 dpi, an 18-pixel em). Glyph images are drawn with their top-left corner at
`(xPos64, yPos64) >> 6` in 4/8/24/32-bpp buffers, keeping brighter pixels already there; metrics are in 26.6 fixed
point. The build copies the font next to each executable (`fonts/`), where the runtime looks for it when the working
directory has none. Freedom Unite draws its menus and dialog text with it. Open: metrics differ from the original font,
so some strings may be wider or narrower than their boxes `[VERIFY on more screens]`. **(2026-10-29)** Characters
Liberation Sans lacks (after the full-width-to-ASCII mapping) come from a second free font, Noto Sans JP Regular (OFL 1.1,
downloaded and checked by `cmake/fonts.cmake`, licence in `third_party/fonts/noto-sans-jp`; OpenType/CFF, which
stb_truetype reads), at the same em and with its advance in the
main font's units: the Japanese release draws its kana and kanji with it. A character neither font has is logged once and
drawn as `_`. `homebrew/fonttest` covers metrics, drawing and clipping.

## 5f. Fallback interpreter

Guest code the static analysis missed runs in an interpreter (`interpreter.cpp`, VFPU in `interpreter_vfpu.cpp`, which
mirrors the recompiler's emitter case by case) instead of crashing; each such function is logged once. Setting
`MHF_INTERPRET_ONLY=1` runs everything except HLE stubs in the interpreter: every homebrew test also runs in that mode
(`homebrew_<name>_interpreted`), which keeps the two execution paths in agreement.

## 6. GE rendering (`platforms/psp/gpu`, `platforms/psp/frontend`): software reference, OpenGL 3.3; Vulkan being built

**Implemented first (2026-10-16)**: a software reference renderer (`platforms/psp/gpu/ge.cpp`) that runs display lists
synchronously on submission and draws straight into guest VRAM: list control flow (jump/call/return/signal/finish,
base/offset/origin), vertex decoding (all formats, morphing, skinning), world/view/projection, lighting
(directional/point/spot, ambient/diffuse/specular, material update), near-plane clipping, perspective-correct
triangles, sprites, lines, points, textures (5650/5551/4444/8888, CLUT4/8/16/32 with shift/mask/offset, DXT1/3/5,
swizzle, clamp/wrap, nearest/bilinear), texture functions, fog, alpha/depth tests, blending (all factors and equations),
clear mode, color masks, block transfers. Not yet: stencil, color test, logic ops, dithering, Bezier/spline patches,
mipmaps, bounding-box branches, face culling (its orientation rule is `[VERIFY]`). `homebrew/getest` checks pixels.

*Clipping rule (as the PSP does it, 2026-10-17)*: triangles are clipped only against the near plane (z > -w in clip
space). There is no left/right/top/bottom clipping; instead, a triangle is discarded whole when any vertex in front of
the near plane maps (screen position + screen offset) outside the 4096×4096 drawing space. Clipping against w ≈ 0
instead produced giant stretched triangles in game scenes; translucent ones (haze layers) that write depth also hid the characters behind them for single frames, which looked like characters popping in and out.
In a picture wider than the PSP's (*Widescreen* below) that space is sixteen times as wide and as high about its middle
(`gpu/guard_band.hpp`, one rule for the GE and the in-between pictures of both GPU renderers; 2026-12-27). Freedom Unite's
wide pictures are drawn from a nearer plane (20 instead of 30 at 32:9, `games/mhfu/host/wide_place.hpp`), and a corner
between the two planes lands outside the PSP's space as soon as it is 158 units above or below the eye instead of 235: a wall
beside the camera lost a whole triangle for a picture or two (seen in the Old Swamp), and one saw through it. The PSP's own
shape and 16:9 keep the PSP's space, and with it what the game itself loses there. `MHF_GUARD_BAND=<times>` sets another
size for wide pictures (1: the PSP's, as before), `MHF_GUARD_BAND_LOG=1` counts once a second the triangles left out
although a part of them belongs in the picture (also those something nearer covers, or whose back it is).
Because it writes real VRAM, render-to-texture and framebuffer reads work by construction; the Vulkan backend will keep
the same state model and use the software path as its reference in tests.

**GE in parallel with the CPU (2026-10-17)**: as on the hardware, display lists run on a worker thread
(`hle_ge.cpp`) in submission order while the game prepares the next frame; stall addresses pause a list until
`sceGeListUpdateStallAddr`; `sceGeListSync`/`sceGeDrawSync` (mode 0) wait for the worker. Signal/finish callbacks are
queued by the worker and delivered in interrupt context. Because the game busy-waits on flags those callbacks set, the
recompiler emits `abi::poll_interrupts(rt)` on every backward branch: a host ticker (every 2 ms) and the GE worker
raise `abi::interrupt_pending`, and the poll runs pending interrupts (GE callbacks, vblank, timers) inside the guest
loop, as a real interrupt would. `MHF_GE_SYNC=1` restores synchronous lists for debugging. The renderer reads and
writes guest memory through direct pointers (no per-pixel bounds checks). Measured on a 2-core cloud VM in the
opening scene: 18 → 25 fps; the software renderer is now the bottleneck (~28 ms per frame), hence the GPU backend.
`[perf]` lines in the log report frames per second and display-list time every 5 s.
`MHF_LATE_FLIPS=1` prints a `[late]` line for each of the game's pictures that came more than 40 ms after the one before
(`MHF_LATE_FLIPS=<ms>`: another limit), for every player's game, two seconds after it: how long after the screen was last
covered (a zone change) and how far a fade covers it (255: all of it), the game thread's CPU time, its longest wait, disc
reads, overlays, calls of the interpreter, its wait for the drawing and what the guest thread that flips waited for, with the places in the
game's code that led there; then the drawing thread's gap, CPU time and steps (display lists, the
shadows' plan, their pipelines and maps when they are made, textures, their checks, looks, pack look-ups and HD text
pages, pipelines, waits for the GPU and for the queue the players share), each with how often. With `MHF_GE_TIMES=1` the lists' time is told apart
into the vertices and what is made of them. Steps can lie within others. Each thread fills its own ring without a lock; without the variable nothing is timed.
`MHF_LOOK=1` lets every player of a test run turn the camera now and then as a person does, standing, walking and fighting
(Freedom Unite, `games/mhfu/host/look_bot.hpp`): only the right stick is held, on a controller's way, so `--analog-camera` belongs
to it (without it the game's d-pad camera turns, at its one speed), and each player needs a scripted input. `MHF_LOOK_SEED=<n>`
draws other swings; one number gives every run the same ones, by game time. Each is told in a `[look p1]` line (when, how
long, the angle, the largest step of a frame); `MHF_LOOK=2` also logs every frame's view. A `[late]` picture of that time says
`turning`, and `[pictures]` counts it apart too.
Where the display's rate is known and a compositor puts the pictures on the screen, a `[pictures]` line every 10 s says for
every view how many different pictures it really showed a second, how often one was shown again, how many never were and how
long they waited, and what the compositor's longest picture was busy with. Pictures made a second (`[vulkan]`) do not tell that. There a
picture shows as late after its moment as the slowest of the last second or two, at most 4 ms (`picture_slots.hpp`): the
in-between pictures take time to draw, the flip's own hardly any. And the compositor takes a view's pictures in turn, not the
newest: both at one rate but not in step, one was shown twice and the next never as often as once in four. One picture at
most waits for that (8 ms at 120 a second; below 100 a second this is left out), and goes when it was not needed for two
seconds. `MHF_PICTURE_ORDER=newest` shows
the newest as it is done, `time` the newest at its moment, `compare` changes between the three ways every 10 s.

**Hardware renderer, OpenGL 3.3 (2026-10-17)**: `platforms/psp/frontend/gl_backend.cpp`, behind the
`gpu::Backend` interface (`platforms/psp/gpu/backend.hpp`). The Ge keeps list processing, vertex decoding, T&L and
near-plane clipping; screen-space primitives go to the backend, which batches them by draw state and draws them with
one ubershader (texture functions, fog, alpha test, depth range) and fixed-function depth/blend/scissor/masks.
- *Render targets*: every framebuffer address drawn to gets a color texture + depth buffer at `--scale N` (default 4,
  i.e. 1920×1088) times its PSP size; up to 48, least recently used dropped.
- *Textures*: decoded on the CPU once (CLUT, swizzle, DXT via the Ge's own decoder) and cached by parameters; the
  content hash (bytes + palette) is checked once per frame and after each palette load. A texture whose address lies in
  a framebuffer the GE has drawn samples that render target directly (render to texture); the target being drawn is
  copied first.
- *Block transfers* out of a render target are blits on the GPU; CPU pixels copied into a drawn framebuffer are uploaded.
- *Presentation*: `sceDisplaySetFrameBuf` queues a flip in order with the lists; the GE thread draws the displayed
  target letterboxed into the window and swaps (no vsync: pacing is the emulated vblank). A framebuffer the GE has not
  drawn recently (movies, CPU-made screens) is uploaded from guest memory instead.
- The GE thread owns the OpenGL context; the main thread only pumps window/input events. Without OpenGL 3.3 the
  frontend falls back to the software renderer (`--software` forces it). F11 or Alt+Enter toggles fullscreen.
- Known gaps: stencil, color test, logic ops, 2×alpha blend factors (approximated), CPU reads of framebuffers (VRAM is
  not updated; `MHF_GL_READBACK=1` copies targets back after every list, for tests), CLUT textures read from a render
  target, Bézier/spline patches. `homebrew_getest_opengl` runs the GE test through it (offscreen EGL, read back),
  `homebrew_getest_opengl_screen` without the read back (its pixels from the screen copy and block transfers).
- Debugging: `MHF_GL_DUMP=<dir>` (+ `MHF_GL_DUMP_EVERY=n`) writes presented frames as PPM.
- *Frame interpolation* (enhancement, `--fps N`, 30 = off by default; tried on the real game at 60, 120 and 180): the
  game's logic runs once per flip at 30 fps, so a higher rate can only come from the renderer. `N` is rounded to a whole
  multiple k of 30, from 1 to 6 (30, 60, 90, 120, 150, 180). The backend keeps the batches of each flip (draw state +
  final vertices). At the next flip it draws that flip's batches again into a scratch target, starting from the previous
  picture, at phase j/k for j = 1 .. k-1, and then shows the flip itself. 3D batches are made again by the second
  design (`frontend/frame_matching.*`, after Yakumo's, MIT, see `THIRD_PARTY.md`): the GE hands the backend every 3D
  triangle before clipping (`Backend::triangle_unclipped`) and the state of every draw (`DrawInfo`: vertex, index and
  texture addresses, vertex type, count, matrices, viewport). Whole draws are matched between flips by that identity;
  instances of one mesh (the terrain is one mesh drawn many times, in an order that changes as the camera moves) are
  paired by where they are once the camera's motion is taken out; the camera's motion is the one most single objects
  agree on, each object (one pair of eye matrices) weighing the square root of its pairs of draws, so a town drawn as a
  few objects of thousands of draws outweighs the walking hunters and the hunter's own pieces, and no single object (a
  house's effect of 1144 draws stuck to the view) outweighs a room; it is followed along its arc; draws
  without a partner follow the camera, and a camera that moved too much is a
  cut. These limits are in centimetres, the unit of Freedom Unite, Freedom 2 and Portable 3rd; Freedom draws its world in
  units of ten metres, so its host says so (`Frontend::set_world_scale`) and every draw is measured in centimetres first. Each in-between picture moves each draw's triangles with its transforms blended to that moment and clips and
  places them as the GE does, so the ground cannot tear; animated (skinned) models blend each point between its two
  flips, in the model or, when the model's own transform turned more than 90 degrees in one flip, in the world (a hunter
  who stops and runs back is turned about in one frame while the animation starts facing the other way). Instances of one mesh (a herd)
  are checked first, each animal as a whole: judged strip by strip, the fast pieces were left out and the animal came apart. 3D batches with sprites or lines, and every batch with `MHF_INTERP_V1=1`, use the first design: they are placed again from the world
  position of every vertex (the GE keeps it, `Vertex::world`) through a camera interpolated between the previous flip's
  view/projection and this one's; vertices that were drawn in the previous flip too (same guest address and same
  drawing command, so a repeated model is told apart) are first moved back toward where they were, so objects that move
  on their own are interpolated as well. In effects (blended, not writing depth), a piece of triangles joined by
  shared points in which a triangle jumped more than twice its own size in one flip is not moved back: a particle system
  reuses the memory of a particle that ended for a new one elsewhere, and moving it back drew the new particle on its way
  from the old one (fragments around footsteps). Layers such as the snow over the terrain never jump like that and keep
  their pairing. Placing the points again, instead of moving the screen-space vertices of
  paired triangles, matters for terrain: the GE clips and culls it differently every flip, so triangle lists never
  match. 2D batches (through mode) are paired with the previous flip's only when they have exactly the same draw state
  (the game alternates two draw buffers, so which one a batch went to does not count), texture object and vertex count (looking ahead up to four batches), and a triangle is moved in screen space only when
  it slid rigidly (no more than 32 PSP pixels, vertices within 1.5 px of each other's displacement) with the same
  texture coordinates. Since every in-between picture starts from the previous picture, sprites that appear, vanish or
  jump would show twice for a moment (item icons, lists): when more than 6 of them change in a flip that does not clear
  the color buffer, that flip is shown as the game drew it (`menus` in the log). A flip that clears first (every 3D
  scene with its HUD) is never skipped for this. Textures are never overwritten in place while recorded batches may still use them (the old one is retired
  and deleted four flips later). Not interpolated, and shown as before: points behind the near plane, a camera that
  turned too much (cuts), batches without a partner, flips whose render target was copied into or sampled while
  being drawn, flips at an already fast pace (< 22 ms) or after a stall (> 150 ms), and the first flip after any of
  those. The in-between pictures are made while the GE has no display list to run (`Backend::next_wakeup`/`tick`, honoured by
  the GE worker) and, when there is time to spare, in the middle of one (below), so a heavy scene shows fewer of them.
  Where even those slow the game down (each one still takes the drawing thread from the next list), `PictureRate`
  (`picture_rate.hpp`, test `psp_picture_rate`) halves the rate, down to the game's own 30, when the flips keep coming late with
  that thread busy, and tries again 2 s later, up to 60 s later each time it does not go well. A picture goes out at
  the next slot of 1/k of the flip interval or, if the GE was busy, as soon as it is free, and it always sits exactly
  on the slot nearest to that moment, so steady motion moves in whole shares of a flip's move; a late picture is shown
  rather than dropped. The GE runs the game's next display list right after each flip (10 to 20 ms in heavy scenes),
  the time of two or three pictures at 180 fps, so some go out in the middle of it (`tick_mid_list`): between two batches,
  without cutting the list or a batch (the first attempt, in October 2026, did, and textures flickered), and not once the
  list draws again a render target the picture reads. `pace_mid_list` allows as many per flip as leave the drawing thread
  idle for a moment, and fewer as soon as flips come late. The vertices are placed by up to four threads (`Crew`). A flip appears (k-1)/k of a frame late:
  17 ms at 60 fps, up to 28 ms at 180. `MHF_FPS=<n>` overrides the option, `MHF_INTERP_LOG=1` prints how often each
  case happens, the pictures put on screen per second and what a picture costs; `MHF_PROFILE=1` (Windows) samples
  where the game's thread and the drawing thread spend their time; `MHF_GE_TIMES=1` splits the display lists' time
  into vertices and primitives (two clock reads per drawing command: slow where a clock read is a system call).
  `homebrew_motiontest_interpolation` checks 60, 90, 120 and 180 fps: about k pictures per flip, equal steps for shapes
  moving a fixed step per frame, and a static shape that stays put (needs pspdev; not run in the last change).
  Limits: the cost of an in-between picture grows with the geometry of the scene, so 180 fps is not sustained in the
  heaviest areas (or with projected shadows on); the output has no vsync yet, so a monitor whose refresh differs from the target may show uneven
  pacing or tearing.
  *In the Vulkan renderer* (`frontend/vk_backend.cpp`, 2026-12-11) frame interpolation works the same way: the parts
  that do not draw (both designs, 2D pairing, the `menus` rule, cuts, the pace rules, the slots, the log) are in
  `frontend/interpolation_replay.*`, taken from the OpenGL renderer; the OpenGL renderer keeps its own copy for now
  (moving it onto the shared file is a change of its own, issue #216). The picture of each flip is copied into one of two
  images, an in-between picture starts from a copy of the previous one with its depth cleared, and an image a recorded
  batch may still read is destroyed four flips after it was replaced, not at once. A flip's matching and the second
  design's work once a flip (`Replay::match_end`, `prepare`) run on one of the process's helpers (`frontend/helper_pool.*`)
  while the drawing thread goes on with the game's next list; the first in-between picture waits for them (up to 2 ms
  for a helper to take them, then the drawing thread does them itself). Projected shadows are applied in every
  in-between picture as with OpenGL (*Projected shadows* in the Vulkan list below); SMAA runs in every in-between picture where it runs in
  the flip's own (after the 3D, before the 2D over it), and widescreen
  and the HUD size are placed before a batch is recorded, so its in-between pictures keep them. `homebrew_motiontest_interpolation_vulkan` runs the 2D check through it (lavapipe), and
  `homebrew_motiontest3d_interpolation_{v2,v1}[_vulkan]` check the same motion in 3D (`homebrew/motiontest3d`: quads
  with their own world matrices over still scenery) by both designs in both renderers at 60 and 120 fps.
  `MHF_VK_DUMP=<dir>` (+ `MHF_VK_DUMP_EVERY=n`) writes every picture shown, in-between ones included.
- *Widescreen* (enhancement, off by default; `--widescreen`, the Video tab changes it while playing; 2026-11-11): in a window wider than 480:272 the game draws its 3D at the window's shape (up to 32:9; the camera hooks in `06-mhfu-module.md` §9) and a picture with 3D in it is stretched to the window. The game can ask for a narrower picture where it is (`Frontend::set_widest`, sides black; Freedom Unite 2026-12-25, `games/mhfu/host/wide_place.hpp`, looked at with the US version): the village's scenery ends beside the PSP's picture, so the village, its houses, the halls and the farm go up to 21:9 (64:27), and the village's camera flights keep to 16:9; quests have no limit. `MHF_WIDE_LOG=1` logs it. 2D drawn over such a picture is narrowed by as much, so it keeps its shape: the quest HUD toward the edge it sits at (the clock's layer to the left, the minimap and the item panel to the right, as the HUD scale places them), everything else toward the middle; what covers the whole screen (fades, backgrounds) is stretched with the picture. A see-through sheet the game hangs on the camera, sized to the PSP's picture, is widened with the picture (`HudLayout::note_3d`): a snowstorm's darkening, and since 2026-12-27 finer ones too, such as Freedom Unite's haze in the forest and hills, areas 8 and 10 (a flat trapezoid of 64 triangles). They are told from beams and dust in the scene by being near, equally far all over, in the middle and over all of the height. Weather of other shapes (Freedom Unite's streaks of rain, which slant away from the camera in several depths, and mist along the ground) is told by its draw's matrices since 2026-12-27: the model turns with the camera and sits at the eye or right in front of it (`HudLayout::hung_on_camera`). Each such sheet is a batch of its own. It is widened where it reaches about as far as the PSP's picture to both sides but not to the wider picture's edges, and left alone where it covers them; particles never are; checked with the game's models and made-up draws, `[VERIFY in the game]`. A narrowed draw is filtered and its texture coordinates pulled in by half a texel, as a sized HUD piece. A screen without 3D (menus, movies, loading) is shown at 480:272. The hunting horn's songs are drawn over the stretched picture, by the HUD at the left edge (top middle and the player's own spot stay around the middle). The in-game menu and the system dialogs keep 480:272. A window no wider than 480:272 and the software renderer change nothing. Both GPU renderers place the 2D with the same code (`frontend/hud_layout.*`, `HudLayout`; `psp_hud_layout` checks it with made-up draws). Name tags over hunters are 2D the game places where the head is (a weapon icon and a draw per letter): a small piece whose bottom sits on the top of a skinned 3D draw (a head or hood) is narrowed toward that draw's middle instead, and the other pieces of the same tag take the same anchor, so the tag stays over the head wherever the hunter is on screen. In a quest the names come another way, without the weapon icon (2026-12-17): Freedom 2 and Freedom Unite draw them letter by letter (8x14 each) in the clock's layer, after the name plates; Portable 3rd draws them all in one go in the layer before its HUD's. They are told apart by that size and place (`quest_tag_letter`, `each_quest_name`) and each is narrowed toward its own middle, so a name stays with its hunter also far away or behind a hill; the HUD size does not touch them either. Before, they counted as a part of the HUD and moved toward the left edge (wide window) or the top left corner (HUD size under 100 %), far from their hunter. Debugging: `MHF_WINDOW_SIZE=2560x1080` opens the window at that size and `MHF_WINDOW_HIDDEN=1` keeps it hidden (with `MHF_GL_DUMP`, wide pictures can be checked without a wide screen).
- *Projected shadows* (enhancement, off by default; `--projected-shadows` or `MHF_SHADOW=1` turns them on; both GPU renderers): the hunter,
  the monsters and, with Whole map shadows, the scenery cast shadows from the game's own light, and sides turned away from
  it go dark. The Video tab of the in-game menu turns them on and off and sets Whole map shadows (`--no-whole-map-shadows`),
  Shadow quality (`--shadow-quality 0-2`, Low by default) and Shadow darkness (`--shadow-darkness 0-100`; 50: as each zone
  was tuned, 0: no shade, 100: half as dark again); the controls file keeps them as `option.projectedShadows`,
  `option.wholeMapShadows`, `option.shadowQuality` and `option.shadowDarkness`. Zones are recognised from their textures
  (`games/mhfu/host/shadow_zones.inc`, made by `games/mhfu/tools/make_shadow_zones.py` from the zone folders of the
  MH2G_KHD texture pack's ini), and the zone settings live in `games/mhfu/host/shadow_textures.hpp`. What casts, the sun,
  the side shade and what is kept from one picture to the next are worked out on the CPU (`frontend/shadow_planner.*`,
  `shadow::Planner`); the renderer only draws the maps and multiplies the shade into the picture. `psp_shadows_gl` checks a
  made-up scene (a box on a floor) with each setting.

Why OpenGL first instead of Vulkan : the same code runs on Windows, Linux and the Steam Deck, it needs no shader
toolchain, and it was the fastest way to 30 fps at high resolution. The backend interface keeps a Vulkan
implementation possible later without touching the Ge.

**Vulkan renderer (experimental, opt-in, being built in steps; issue #216, 2026-12-11)**: `--renderer vulkan` (or `MHF_RENDERER=vulkan`)
picks it (mhfu, mhf1, mhf2, mhp3 and the homebrew runner), `--renderer gl` is the default; Vulkan is experimental and
OpenGL stays the default for now: the Vulkan renderer has every enhancement the OpenGL one has (2026-12-13), and stays opt-in
until it has been played enough. What it does:
  Two players' shadows are worked out at their pictures' full size (one player's, and three or four's, at half of it each way).
  When the GPU has no time left for that, both views' go down to half (`frontend/shadow_load.hpp`, `ShadowLoad`, one for all
  views of a GPU; `psp_shadow_load`): where pictures are shown on time (a console) once it was busy 90 % of half a second, else
  when flips come late while it is busy. Only if that is not enough, in-between pictures are left out. The full size comes back when it would
  leave a fifth of the time free: right after a zone has loaded for
  both players, or after 20 s of that, longer when it was too early. The
  ambient occlusion keeps its size. Each change is logged; `MHF_SHADOW_DOWN=1` or `2` keeps one size.
- *Window*: SDL makes the window with `SDL_WINDOW_VULKAN` and hands over the loader (`SDL_Vulkan_GetVkGetInstanceProcAddr`)
  and the surface (`SDL_Vulkan_CreateSurface`, `SdlHost::vulkan_window`). Every function is loaded through it
  (`frontend/vk_api.hpp`); nothing links against a Vulkan library, so a machine without Vulkan still runs OpenGL. The
  headers are the Khronos ones SDL3 carries (`cmake/vulkan_headers.cmake`); `-DMHF_VULKAN=OFF` leaves the renderer out.
- *Device* (`frontend/vk_context.*`): Vulkan 1.1 and `VK_KHR_swapchain`, a queue that draws and presents to the window;
  a discrete GPU before an integrated one before a CPU driver (`MHF_VULKAN_DEVICE=<index>` picks one, none
  when that one cannot draw; `MHF_VULKAN_VALIDATION=1` turns on the validation layer where it is installed).
- *Fallback*: when the window cannot be made for Vulkan, or there is no loader, no driver or no such device, the window is
  made again for OpenGL (`[frontend] no Vulkan: using OpenGL`), which falls back to the software renderer as before.
- *Presentation* (`frontend/vk_present.*`): pictures are letterboxed into the swapchain's image as OpenGL does. As in
  OpenGL, the emulated vblank paces and the swap never waits: `MAILBOX`, else `IMMEDIATE`, else `FIFO` (the only mode
  every driver has). A resized window gets a new swapchain. The device and the swapchain are made on the main thread
  when the window opens, so that a failure can still fall back to OpenGL; the renderer then uses them on the GE thread.
  Where the renderer itself cannot start, the software renderer draws and its 480x272 picture is shown through the
  same swapchain (nearest filtering, as SDL's 2D renderer shows it).
- *The GE's core drawing* (`frontend/vk_backend.*`, 2026-12-11): the OpenGL renderer's model, ported. Every framebuffer
  drawn to is a color and depth image at `--scale N`, up to 48, the least recently used dropped; primitives are batched
  by draw state into one ubershader (`vk_shaders/draw.*`: texture function, fog, alpha test, depth range) and
  pipelines keyed by blending, color mask and depth test (the rest is dynamic state or push constants), so a scene needs
  a handful of pipelines; `MHF_VK_PIPELINE_CACHE=<file>` keeps them between runs (with a checksum: a
  damaged file is made anew). Textures and palettes are decoded on
  the CPU and cached by parameters, their content checked once per flip and after each palette load; a texture inside a
  drawn framebuffer samples the render target (a copy when it is the one being drawn). Block transfers between
  framebuffers are blits on the GPU, CPU pixels copied into a drawn framebuffer are uploaded, and copies out of one into
  RAM read the target back. The picture shown is copied back into its framebuffer at 480x272 every fourth flip
  without waiting for the GPU (games read it, as with OpenGL). A change of the internal resolution
  while playing keeps what the targets hold, as with OpenGL; a higher one there is no memory for is not taken, and one
  that does not fit at the start is halved (`psp_vk_scale`). The system dialogs and the in-game menu are drawn over the
  picture with the same 150 ms fade, the in-game menu over the blurred picture (*SMAA and the menu's blur* below). Render targets stay in the `GENERAL` layout with
  full barriers between passes: simple, and cheap on the GPUs measured so far, to be refined where measurements show it.
  Same gaps as OpenGL:
  stencil, color test, logic ops. Debugging: `MHF_VK_DUMP=<dir>` (+ `MHF_VK_DUMP_EVERY=n`) writes the pictures shown as
  PPM, like `MHF_GL_DUMP`; `MHF_VK_READBACK=1` copies drawn targets back into VRAM after every list, for tests.
- *Frame pacing* (2026-12-11): the Video tab's **Measure frame pacing** works as with OpenGL (`07-launcher-ux.md`);
  a picture counts when it was handed to the window, and "swap" is the submit and the present, which never wait for
  the display. Its results start with "Vulkan". `MHF_PACING_CAPTURE=<seconds>` starts the same measurement that long
  after the window opened, with either renderer, and logs the result (`[frontend] frame pacing: ...`), so renderers
  and machines can be compared without the menu. `psp_frame_pacing_vk` checks the flips and the counting.
- *Widescreen and the HUD scale* (2026-12-12): as with OpenGL, from the same placement (`HudLayout`, the HUD scale
  below): batches hold the draws of one of the game's layers, a placed 2D batch's vertices and scissor move with it and
  its texture is filtered (clamped where it stays inside it), a weather overlay is widened, and a picture with 3D in it
  is letterboxed to the window's shape (`vk::Presenter::Layer::aspect`). The game's camera needs nothing per renderer
  (`06-mhfu-module.md` §9). `psp_widescreen_vk` draws made-up 3D and 2D in a 2:1 window and checks the targets and
  the window, with widescreen on and off and the HUD at half its size, and a split-screen view of 8:3 with frame
  interpolation: each session works out `wide_aspect` from its own view (`SessionIO::view_pixel_size`), so in split
  screen every player's picture has the shape of their part of the window, and in-between pictures take the shape of
  their flip; a weather overlay is recorded as placed and widened whenever it is drawn.
- *Screens without 3D in a wide view* (2026-12-28): what is behind the game's menus and loading screens is one texture over
  the whole screen, with the headings, windows and letters drawn over it. A game names those that hold no text of their
  own by their content (`backdrops.hpp`; Freedom Unite's are in `wide_backdrops.hpp`): such a picture fills the view in shape, its
  top and bottom cut off, and the rest is placed as over 3D, whether a model stands there or not. The loading
  screen's map keeps the hunting grounds in the view and the marks on it move with it; it also fills the view where a place's
  scenery is kept narrower. With both GPU renderers. A picture nobody named (the title, the choice of the language, movies)
  keeps its shape, and with Vulkan its outermost pixels run on beside it, soft and darker
  (`VulkanBackend::sides`, `sides.frag`), instead of black bars. `MHF_WIDE_BACKDROPS=0` and `MHF_SOFT_SIDES=0` give the old look;
  `MHF_HUD_LOG=1` lists the hash of every texture that could be such a picture (`[backdrop]`). Checked by `psp_hud_layout` and
  `psp_post_vk` with made-up pictures.
- *One black flip* (2026-12-28, Vulkan): changing zones, Freedom Unite clears the screen to black for one flip between the hunt and the
  loading screen, a flash. When a flip is only cleared to black and the one before showed something and was not being faded out
  (`HudLayout::cut_to_black`), the last picture stays for that flip; the next is shown whatever it is. `MHF_BRIDGE_BLACK=0`
  shows the flash.
- *Effects between two flips* (2026-12-30, frame interpolation): a flat effect of a shared mesh (dust, a bolt) that moved more than 60
  units is taken for another one, unless that is at most 0.4 of its size or it goes on as it moved and grew in the flip before
  (`CutThresholds::flat_effect_share`, `flat_effect_steady`); it is looked for where it would be by now, standing
  as it did (the sheets of one cloud share a place, each turned its own way; over 60 degrees is another one). A big monster that leaves the
  view, and most of the draws with it, is no cut while the world stands still but for the camera (`min_still_pairs`). In the Vulkan
  renderer, what is drawn in one of the two flips only fades in, or out where it was (`Replay::soften_changes`): small draws of the
  game's effects' layers, by their alpha, or by their colours where light is added, at most 1024 triangles a flip fading out, drawn with
  a batch of the same state (none: it vanishes at the flip). Not a refused pair, one drawn anew in the other's place, or a faint one:
  those would pulse. The shadows' mask is drawn again for each in-between picture whose effects move or fade. `MHF_SOFT_PAIRS=0` fades
  nothing; `MHF_EFFECT_LOG=1` writes a line for each flip with such effects (`[effects]`) and why a flip was not blended. Checked by
  `psp_frame_matching` and `psp_interpolation_replay`.
- *SMAA and the menu's blur* (2026-12-12): as with OpenGL. SMAA 1x (the same `third_party/smaa/SMAA.hlsl` and preset,
  compiled for Vulkan by `vk_shaders/smaa_*` through `vk_shaders/smaa.glsl`) runs once a flip on the 3D drawn into a
  screen-sized target, when the 2D over it begins: the visible 480x272 at the internal resolution is copied out, its
  edges and blending weights are worked out in two passes of their own, and the third pass draws the blended picture
  back into the render target (its depth untouched), so the HUD and text drawn after it stay sharp. A picture with no
  2D after its 3D gets its SMAA when it is shown (the OpenGL renderer leaves such a flip's own picture out), and
  in-between pictures get theirs at the same place in their batches. With the in-game menu open
  (`OverlayImage::continuous`) the picture shown is cropped to the view's shape, shrunk to 320x180, blurred three times
  (`vk_shaders/blur.*`, the OpenGL renderer's shader) and darkened, and fills the window or the player's part of it
  in split screen, with the menu on top. Both cost nothing while off; what is on when the game starts (SMAA, the projected
  shadows' pipelines, the flames) is made with the renderer, since made with its first picture it could hold that up for a
  fifth of a second where the driver had not kept the pipelines yet; the rest on first use. Unlike the OpenGL
  renderer, the Vulkan one does not draw the last picture again while the game shows nothing new behind the menu.
  `psp_post_vk` checks that SMAA smooths slanted 3D edges and nothing else (flat areas and the 2D after it stay as they
  were), in the flip's pictures and in between at 60 fps, and that the menu's background fills a 2:1 view, cropped,
  blurred and darkened.
- *Texture packs and HD text* (2026-12-12): as with OpenGL (*Texture packs* below), from the same code: `textures::Replacer`
  (`frontend/texture_replacer.*`: the player's pack, the built-in textures, the loader, dumps) and `HdText`
  (`frontend/hd_text.*`: the HD pages and glyph sheets), which both renderers use; each keeps the images on the GPU its
  own way. A pack image is an image of its own with the levels the pack gives, or, with the Mipmaps choice (always for
  the built-in images), a full chain made by linear blits; samplers with mip levels and anisotropic filtering are made
  when first used (the device's `samplerAnisotropy`, when it has it). An HD page is an image with a full mip chain
  changed in place, between two render passes of the drawing's own commands, where the game's page changed (that part
  of every level blitted again): draws before it read the page as it was, as with OpenGL. The same limits (6 images a
  flip, 1 GB of pack images, `MHF_TEXTURE_*`), the same menu switches. `psp_texture_pack_vk` and `psp_texture_pack_gl`
  (one source, `tests/test_texture_pack_draw.cpp`) draw a made-up texture replaced by a made-up pack's image, at its
  size and from its mip levels, a second pack as the built-in one, the menu turning the pack off and on, and a page of
  two glyphs drawn as HD text and drawn again where it changed.
- *Projected shadows* (2026-12-13): as with OpenGL (*Projected shadows* above), from the same code: `shadow::Planner`
  (`frontend/shadow_planner.*`) decides what casts, the sun, the side shade, the kept scenery's map and the player's
  pieces in between, and both renderers draw what it decides with the same shaders (`vk_shaders/shadow_*`, ported line
  for line from `gl_shaders.hpp`; depth 0..1 where OpenGL's is -1..1). Two maps of the chosen size (2048, 4096 or 8192;
  `D32_SFLOAT`, else `D16_UNORM`) with an R8 image of what is scenery, the small maps (below), the kept scenery's map
  copied in by `vkCmdCopyImage`, the factor at the picture's size (at half or less of it each way from twice the PSP's
  resolution on), the side shade over it, then multiplied into the render target through a framebuffer of its colour
  alone while its depth is read: the render targets' depth is made sampled (the first of `D32_SFLOAT`, `X8_D24`,
  `D24S8`, `D16` that can be both attachment and sampled; none: no shadows, logged). The mask of see-through effects
  (`R32G32B32A32_SFLOAT` where it blends, else `R16G16B16A16_SFLOAT`) is drawn with the draw pipeline against the
  target's depth. The passes' numbers go in one uniform block per draw (a dynamic offset into 128 KB per frame), a map's
  pieces in push constants. Effects are drawn without writing the depth, as with OpenGL; images a kept piece samples stay
  four flips. In-between pictures redraw the small maps and look the flip's maps up through the scenery's motion, which
  the biggest pieces vote on (`Replay::scene_motion`, the OpenGL renderer's votes); the choice of what is an effect looks at
  the flip's vertices of the batch, not the in-between ones. `psp_shadows_vk` and `psp_shadows_gl` (one source,
  `tests/test_shadows_draw.cpp`) draw a made-up box on a floor and check its shadow off and on, at each quality and at
  twice the resolution, the darkness, whole-map shadows off (the box is no character), a see-through sheet over the
  shadow (the mask) and, with Vulkan, in-between pictures at 60 fps.
- *Small maps for the characters near the camera* (2026-12-28; Vulkan only): the big map covers 32000 units, 3.9 to 15.6 a
  texel, and is drawn at each flip; the player's own has 1.56 and follows the in-between pictures. Next to it, in one atlas of
  2048 x 2048, lie one large field (a monster: 1.56 to 6.3 units a texel, by its size) and eight small ones (villagers, cats, other
  hunters: 1.56), four small ones with three or four views, and a second large
  one, for another monster, in the place of the last four small ones. `shadow::FigureFields` (`frontend/shadow_figures.hpp`)
  gives them to the characters that are biggest in the picture and lets them keep them until another is 1.3 times as big; one
  that changes maps does so softly. A character with a field is left out of the big map, and where several shadows meet
  the darkest counts, so none is twice as dark. The player's own map is only for its hunter (`shadow::HunterFinder`): with a
  long weapon swung the hunter is bigger than the 300 units people are, and the monster beside it was taken for it. Each time
  that one went back to the big map, its shadow was missing in the in-between pictures, whose map of the flip before did not
  have it: it flickered. OpenGL asks for no fields and draws as before.
  `MHF_SHADOW_FIGURES=0` turns them off, `=ab` in turns of three seconds (with `MHF_VK_GPU_TIME=1 MHF_VK_GPU_STEPS=1` the
  GPU's steps of each turn are logged as `[lab] variant 1` with them, `0` without), `=large` the
  same with the monster's field alone, `MHF_SHADOW_FIGURES_LOG=1` tells who has which, and whenever a monster's
  shadow goes to another map or its field grows, with the number of such changes within half a second. `psp_shadow_figures`, `psp_shadows_vk` (`check_figures`,
  `check_monster`, `check_two_monsters`).
- *Fires* (enhancement, off by default; `--fire enhanced`, *Fire* in the Video tab; Freedom Unite): the light of a fire, whose
  strength the game rolls anew for each of its 30 pictures a second (64 to 127), is led softly, each fire with a rhythm of
  its own, and its flame is worked out in a shader in place of the 16 pictures of 16x16 pixels, with a glow and a little
  warm light around it; the house's candles blend their two pictures. `frontend/fire.hpp` knows the textures by what they
  show (the same on the US and the EU disc) and leads the time, which stands still when the game's fires do; the game itself
  is not touched. The flames go over the 3D in one pass, where the 2D begins, hidden by the scene's depth; seen from
  well above, a flame leans towards the eye (`View::lean`). A texture pack's own
  flames show with the setting at Original; Enhanced draws its own in their place (and blends the pack's candles, leads its
  light); with three or four players on a screen the glow and the warm light are left out.
  `MHF_FIRE=original|light|flames|full` chooses a level, `MHF_FIRE_TURNS=<seconds>` shows them in turn (with
  `MHF_VK_GPU_STEPS=1` the step `fire` is their time, told as `[lab] variant 0` to `3` with turns under 4 seconds; the shadows'
  `ab` waits meanwhile). Tests: `psp_fire`, and with a texture pack `psp_texture_pack_vk`.
- *HDR10* (enhancement, off by default; `--hdr 1`; Freedom Unite): on a display that offers an HDR10 swapchain
  (`VK_EXT_swapchain_colorspace`, 10 bits, BT.2020, PQ) the picture is put together as ever, at the window's size, and one last pass
  converts it (`vk::HdrPass`, `hdr_out.frag`; the same in C++ in `hdr_color.hpp`): white at 203 nits, the rest by a 2.2 power
  curve, as an SDR display shows it. The enhanced fires' flames go above white, up to 800 nits, and so does the light the game's
  effects add to the scene (a monster's fire, explosions, lightning, sparks), by how bright it is, up to 600 (`hdr_effects.hpp`: not the
  2D, not the map's own light, not what is blended by its alpha): the renderer keeps how much each part
  of a picture glows beside it (`Target::glow`), takes away what the game draws over it (the display, text), and hands it on in the
  alpha, which the overlays and the split screen's compositor take their share of in the same way. In-between pictures have a glow of
  their own; the menu's blurred background has none. Captures are the picture before the conversion. Without such a display, or with the
  option off, nothing of this is made and the picture is what it was. `MHF_HDR_WHITE`, `MHF_HDR_FIRE` and `MHF_HDR_EFFECTS=<nits>` change the
  brightnesses (the last at 0: effects stay as they are); every 1200 pictures `[vulkan] HDR effects` tells how many draws glow. Tests: `psp_hdr_vk`, `psp_vk_present`, and the glow in `psp_texture_pack_vk`.
- *The hunting horn's songs* (2026-12-13): as with OpenGL. The renderer tells the frontend at every flip whether it
  drew the quest HUD (`LiveSettings::quest_hud`, from `HudLayout::finish_flip`), and the frontend's card (with the
  sharpness gauge and the gathering hints, which wait for the HUD too) comes as the system dialogs do, in the overlay
  drawn over every picture, those in between the flips too, at the overlay's shape (widescreen: the stretched picture's).
  In split screen each player's session has its own `LiveSettings` and overlay, so the songs show in that player's view,
  by that player's HUD. The Game tab's "Move them anywhere" works with either renderer. `psp_horn_songs_vk` and
  `psp_horn_songs_gl` (one source, `tests/test_horn_songs_draw.cpp`) draw a made-up quest HUD in a 2:1 window with
  widescreen on at 60 fps (Vulkan: into a split-screen player's view) and check that the HUD is reported, that a made-up
  card is in every picture at the window's left edge, and that it goes without the HUD and with the songs switched off.
- *Shaders*: GLSL in `frontend/vk_shaders/`, compiled to SPIR-V by `frontend/vk_shaders/generate.py` (glslangValidator)
  into `frontend/vk_shaders.inc`, which is checked in, so the build needs no shader compiler. The file records the
  SHA-256 of every source (with the files it includes: the SMAA passes take in `vk_shaders/smaa.glsl` and
  `third_party/smaa/SMAA.hlsl`) and the glslang version: `psp_vk_shaders` fails when a source changed without running the
  script, and with the same glslang version it also compiles them again and compares the SPIR-V word for word.
- Tests (label `vulkan`; lavapipe in CI, skipped without Vulkan): `psp_vk_present` shows a picture through the swapchain
  of a hidden window and reads it back pixel for pixel, also letterboxed after the window is resized;
  `psp_widescreen_vk` draws made-up 3D and 2D in a window of 2:1 and checks the targets and the window, with widescreen on
  and off and the HUD at half size (`psp_hud_layout` checks the placement itself, without a GPU);
  `homebrew_getest_vulkan` runs the GE test through the Vulkan renderer (`MHF_VK_READBACK=1`), and
  `homebrew_getest_vulkan_screen` without the read back, as a game runs (its pixels from the screen copy and block
  transfers);
  `homebrew_getest_vulkan_fallback` (no loader), `homebrew_getest_vulkan_no_driver` (a loader without a driver) and
  `homebrew_getest_vulkan_no_device` (`MHF_VULKAN_DEVICE` names no device, so the window made for Vulkan is made again)
  must fall back to OpenGL.

Remaining components for a fuller hardware backend (Vulkan or extending this one):
1. **List interpreter**: walks the list, keeps GE state (~256 registers), detects draw calls.
2. **Vertex decoder**: converts GE formats to a fixed format; specializations per format.
3. **Shaders**: ubershader or per-state generation (T&L, lights, fog, texturing, alpha test, color test, blending). Emulate in
   shader what Vulkan lacks (ABSDIFF, 2×SRC, per-bit mask, color test, stencil-in-alpha).
4. **Texture cache**: by address + format + CLUT + hash; deswizzle; CLUT shift/mask; DXT.
5. **Framebuffer manager**: each GE framebuffer ↔ a Vulkan image; detect textures reading a framebuffer (render-to-texture), copies
   to/from RAM, depth reads. The hardest part; start with what FU needs.
6. **Scaling**: internal resolution ×N; widescreen as an enhancement (done, 2026-11-11: see the GL backend).

Behavior references: PPSSPP docs, ACX recomp's `runtime/gpu` (respect its license).

### Texture packs (`frontend/texture_pack.*`, `frontend/texture_images.*`, `frontend/texture_replacer.*`)

HD texture packs in PPSSPP's format: a folder with a `textures.ini` naming PNG or KTX2 images by key. Nothing of a pack is
shipped; the player downloads one (KHD for this game: one ini per release, in its `MAIN` folder) and the launcher passes
its folder (`--texture-pack`, or `MHF_TEXTURE_PACK`).

- **Which ini.** `textures.ini`, plus the override its `[games]` names for the release being played; or, for packs with one
  ini per release instead, the one named for the release's region (`textures_FU_EU.ini` for `ULES01213`, `*_US*`, `*_JP*`).
  `Pack::locate` finds the pack inside a chosen folder: itself, a single sub-folder with an ini (or `MAIN`), or PPSSPP's
  `PSP/TEXTURES/<id>`.
- **In a ZIP archive.** `--texture-pack` also takes a ZIP file (`frontend/zip_archive.*`), read where it is: its list once, an
  image when it is needed, by the loader's threads side by side. Stored and deflated files and ZIP64; the pack may lie in folders
  of the archive, at any depth. One with a password, another compression or no end (half a copy) is refused with the reason;
  names leading out of it are left out, and every file is checked against its checksum. An archive on a drive that was away is
  opened again. Reading costs little beside decoding the PNGs: with 1400 images of a real pack, loading took as long as from
  the folder with a ZIP that only stores them, a fifth longer with one that compresses them.
- **Keys.** As PPSSPP makes them: the texture's address (28 bits) shifted up, its dimension word, and for CLUT formats
  XXH32 of the palette as the last load left it (plus the entries the index offset reaches, up to the most any load wrote)
  xored with the CLUT format command word; then the data hash (`quick`, `xxh32` or the low half of `xxh64`) of the texels
  the texture uses (the buffer width rounded to 16-byte units; rows narrower than the buffer hashed one by one and folded;
  512-tall textures drawn in through mode only down to the lowest row drawn; `[hashranges]`, `reduceHash`,
  `[reducehashranges]` and the DXT1 skips honoured). `ignoreAddress` and `reduceHash` are turned off with `quick`, as
  PPSSPP does. Lookups try the full key, then the wildcard forms in PPSSPP's order; an empty entry keeps the game's texture;
  images in the pack's top folder named by their key count too; names leaving the pack (`..`) are refused, and a name in
  another case is found again (Linux).
- **When.** A key is made only when the backend uploads a texture (its content changed), never per draw. Until the pack's
  image is decoded the game's own texture is drawn; loader threads (a third of the cores, 1 to 3) decode KTX2 through Basis
  Universal (UASTC/ETC1S, zstd) and PNG through stb_image, with the mip levels a file or the pack (`_1`, `_2`...) gives.
  At most six images a flip are sent to the GPU, each with the mip levels the pack gives (none made: an image of one level is
  sampled at full size, as PPSSPP, sharp at a distance; `--pack-mipmaps`, the launcher's Mipmaps choice, or
  `MHF_TEXTURE_PACK_MIPMAPS=1` makes them: `glGenerateMipmap`, or blits with Vulkan), with anisotropic filtering up to 16x (as PPSSPP;
  surfaces seen at a slant stay sharp; `--anisotropy 1|2|4|8|16`, 1 being off, caps it below what the GPU offers);
  `[filtering]` overrides the game's filter. A `[hashranges]` image covers part of the
  texture, so its coordinates are scaled; it is given by an address, so for the game's other releases the same bytes are also
  looked for at any address in a texture whose rows are as wide as that part (`Pack::match`). Pack images on the GPU are kept within 1 GB (`MHF_TEXTURE_PACK_MEMORY` in MB):
  past it, those drawn least recently go and are loaded again when drawn. Decoded images nobody took are dropped past
  512 MB. A failed image is not retried.
- **Before they are drawn** (`core/host/texture_use.*`, for every console). A key needs the texture's bytes, so an area's
  images were only known at its first picture, and the game's own textures showed for up to a second after a loading screen.
  But the game reads the same places of its disc (`core/host/disc_reads.hpp`) each time it loads an area: what was drawn in the
  seconds after each place was read is learnt, and those images (the ones that followed at least half of the times) are decoded
  and sent to the GPU as soon as the place is read again, behind the loading screen. Learnt per pack in
  `texture-use/` in the launcher's data folder, a line a visit; deleting it only means learning again. Freedom Unite with KHD:
  46 textures of the village were the game's own for 0.56 s; now 0.16 s the first time and none after.
- **Measured** (village, KHD, EU, 180 fps): 74 textures replaced, 13 not in the pack, 74 images decoded at about 13 ms each
  on the loader threads, about 250 to 370 MB on the GPU, the game's own drawing time unchanged (about 15 ms a frame).
- The in-game menu's Video tab turns the pack off and on (every texture is uploaded again). `MHF_TEXTURE_LOG=1` logs each
  texture's key and what the pack does with it, and a summary every 300 flips; `MHF_TEXTURE_DUMP=<folder>` writes every
  texture the game uploads, once, as `<key>.png` with a `textures.ini`, which makes the folder a pack to edit (an edited
  image is never written over).
- **HD text**: the game draws its text from two 4-bit pages (256x256, palette) that sceLibFont fills: one built at
  boot (digits, Latin letters) and a cache it fills as new characters appear (accented letters, kana, kanji), whose
  content changes with what has been shown, so no key can name it. The runtime keeps every glyph it draws into a page
  (`mhf/psp/font_glyphs.hpp`: where, which character, and the same glyph drawn at 8 times the size from the same
  font), and the GPU renderers draw a page at 8 times its size whenever it changes (`frontend/hd_text.*`): the texture as the game has it,
  scaled up, with every glyph still in it (something other than the background in its box) drawn again sharp, with
  mip levels. Every release, every character, no pack needed.
  - **Glyph sheets**: an artist's drawing takes the font's place, a sheet per block of 256 code points,
    `glyphs-XXXX.png` (XXXX the block's first code point in hex), 16 x 16 cells of 32 pixels at the PSP's size or any
    whole multiple of it, character c in cell c & 0xFF (row-major) with its pen at (6, 24) in the cell; white on
    transparent, the alpha is the coverage (a sheet without alpha: its grey). A sheet is decoded away from the
    drawing thread when a glyph of its block is first wanted (the font draws it meanwhile, and the pages are drawn
    again when it arrives), three are kept decoded at a time, and the glyphs taken from them are kept on their own.
    MHForever ships Kaneda's sheets for every block in `fonts/hd-text/` (greyscale). They are looked for in the player's pack folder first, then in
    `fonts/hd-text/`. `MHF_GLYPH_SHEETS=<folder>` writes the font's own sheets to draw over (Latin text, stars,
    Japanese punctuation, kana and full-width forms at start, any other block once a glyph of it is drawn;
    `MHF_GLYPH_SHEETS_ALL=1` adds every block of kanji).
  - **The boot page as one texture**: MHForever also ships the European and North American boot page drawn at 16
    times its size by Kaneda, as a built-in pack in `fonts/hd-text/` (from `assets/hd-text/`), drawn with or without
    the player's pack (the player's wins for the same key). A pack's image for a page takes the place of the HD page.
- Not supported: zipped packs (unzip them), DDS and ZIM images, and `[indexed]` (palette-index images).

### HUD scale (`frontend/hud_layout.cpp`)

The player can shrink the hunting HUD (`--hud-size 50..100`, the in-game menu's Video tab). The renderer (OpenGL or
Vulkan, with the same `HudLayout`) recognizes it
by the order the game draws it, every flip on its own: the clock in the top left corner first, then the health and
stamina bars, the sharpness and the name plate; then whatever lies in the minimap's square in the top right (only the
visited areas until the map is taken from the supply box); then the item bar in the bottom right. Each part shrinks
toward its corner: its vertices and its scissor are scaled about that corner, its texture is filtered so the art does
not shimmer, and clamped when the draw stays inside it (a repeating texture keeps repeating). Everything else (menus,
the village, the start screens) is drawn as the game draws it. `MHF_HUD_LOG=1` describes the 2D draws of every 300th
flip, and any flip with something in the clock's corner where no HUD was found. The renderer also tells the frontend, flip by
flip, whether it found the quest HUD (`LiveSettings::quest_hud`): the hunting horn songs are shown only then, placed out of
the HUD's way at its size (`psp_frontend.cpp`, `song_anchor`).

Portable 3rd draws its whole quest HUD in one layer, in another order (`third_hud_clock`, 2026-12-24): the sharpness gauge,
the minimap and the item panel, then the clock with the bars and the name plates, and last the text of both sides, often in
one draw. The layer is known from the last flip until its clock comes, and that text is placed letter by letter. The four
PSP games take `--hud-size`. In a wide window the pieces go to the edge they hang from, in Portable 3rd too.

**Screen display (2026-12-29)**: the same layers tell what may be left out of the picture (`ScreenDisplay`,
`screen_display.hpp`; `HudLayout::leaves_out`): *All*, *No names*, *Names only*, *Off*. Names are those over the heads: the letters in a
quest, the tags with their weapon icons in the village and the halls. The rest of the display is the clock's layer with the
hunters' plates, the online hall's list of players, the minimap, the item bar, the sight, the door prompt and the
red arrow over who has something to say, which is a 3D draw known by its texture (`Frontend::set_display_signs`). A piece left out collapses to
a point instead of its draw being dropped, so what goes by the order of the draws (the shadows, the pairing for the pictures
in between) is the same at every step. Anything not recognised stays: windows, menus, loading screens and messages. At *All* nothing is looked at. Only Freedom Unite offers it
(its layers were measured on the US version), with the GPU renderers.

Scaling the menus too was tried and dropped: the game hands over loose 2D draws only, nothing says which belong to one
panel or which corner a panel hangs from, and every rule that guessed it from positions pulled some menu apart or made
screens change size back and forth. Doing it well needs the game's own layout code (where each element is anchored).

## 7. Debugging

- Overlay (ImGui, F4 like ACX) showing: FPS, threads, recent HLE calls, unimplemented NIDs, fallback-interpreter counters, active
  overlays, framebuffer/texture viewer (local only).
- File log with configurable level; "copy report" button (no game data) for testers.
