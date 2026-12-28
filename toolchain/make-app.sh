#!/usr/bin/env bash
# Builds the PS5 app, in one go. Everything runs in Docker containers; nothing is uploaded and no disc image is needed: the app
# translates the game on the console, from the disc image the player puts there.
#   toolchain/make-app.sh
#   toolchain/make-app.sh --module <image.iso>   for development: only a disc's game module, translated on this machine
# What is done already is not done again, so a run that was interrupted goes on where it stopped.
#   JOBS=<n>   compile jobs at a time (default 8; fewer if Docker runs out of memory)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; B="$ROOT/toolchain/b.sh"
MODULE=""; [[ "${1:-}" == --module ]] && { MODULE=1; shift; }
if [[ -n "$MODULE" ]]; then
  [[ $# == 1 && -f "$1" ]] || { echo "usage: toolchain/make-app.sh --module <image.iso>" >&2; exit 1; }
  ISO="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
elif [[ $# == 1 && -f "$1" ]]; then # as it was called until December 2026
  echo "note: the app is built without your disc image now; put the image on the console (at the end it says how)"
elif [[ $# != 0 ]]; then echo "usage: toolchain/make-app.sh" >&2; exit 1; fi
IMG="${MHF_IMG:-mhforever-ps5-build:3}"; BASE="${MHF_BASE_IMG:-mhforever-ps5-base:b0}"
export JOBS="${JOBS:-8}"
LOGS="$ROOT/build/log"; DATA="$ROOT/build/player"; mkdir -p "$LOGS" "$DATA"
step() { # <name> <command...>: its output goes to a log
  local name="$1" start=$SECONDS; shift
  echo "==> $name"
  "$@" > "$LOGS/make-$name.log" 2>&1 || { tail -15 "$LOGS/make-$name.log" >&2; echo "error: $name failed; everything it said: $LOGS/make-$name.log" >&2; exit 1; }
  echo "    done ($((SECONDS - start)) s)"
}
inside() { # <command>: in the build image, with the disc image to read and the folder the installer writes to
  docker run --rm --security-opt label=disable --platform linux/amd64 -v "$ROOT":/work -v "$ISO":/iso/image.iso:ro -e MHF_DATA_DIR=/work/build/player \
    -e JOBS -w /work/mhforever "$IMG" bash -c "$1"
}
if [[ -n "$MODULE" ]]; then
  . "$ROOT/ps5/tools/disc-id.sh"; FOUND="$(disc_id "$ISO")" || exit 1 # a wrong image is told now, not after the long steps
fi
for c in git curl python3 docker; do command -v "$c" > /dev/null || { echo "error: $c is not installed" >&2; exit 1; }; done
docker info > /dev/null 2>&1 || { echo "error: Docker is not running, or you may not use it (Linux: sudo usermod -aG docker \$USER, then log in again)" >&2; exit 1; }
[[ "${ISO:-}" != *:* && "$ROOT" != *:* ]] || { echo "error: Docker cannot take a ':' in a path: rename the folder (or the image)" >&2; exit 1; }
(( $(docker info -f '{{.MemTotal}}') > 7000000000 )) || echo "warning: Docker has less than 7 GB of memory; if a compiler is killed: JOBS=2 toolchain/make-app.sh ..." >&2
FREE=$(df -Pk "$ROOT" | awk 'NR==2 {print int($4 / 1048576)}')
[[ -d "$ROOT/third_party" ]] || (( FREE >= 30 )) || echo "warning: only $FREE GB free, a first build needs about 30" >&2

docker image inspect "$BASE" > /dev/null 2>&1 || step base-image "$B" base
docker image inspect "$IMG" > /dev/null 2>&1 || step build-image "$B" image
if [[ -n "$MODULE" ]]; then
  # MHForever's installer and recompiler
  step tools inside 'cmake --preset linux-clang -B build/launcher -DMHF_BUILD_LAUNCHER=ON -DMHF_BUILD_TESTS=OFF &&
    cmake --build build/launcher -j$JOBS --target mhf_launcher_cli mhf_recomp mhfu_extract_overlays'
  # (What the containers wrote belongs to root on Linux: a container removes it and marks it, too.)
  # This disc's installation from before; the other disc's stays, its copy command still needs it.
  step clean-up inside "rm -rf /work/build/player/games/$FOUND /work/build/player/launcher.json"
  step game-program inside 'build/launcher/launcher/MHForever-cli --install /iso/image.iso --in-place'
  DISC="$FOUND"
  [[ -f "$DATA/games/$DISC/executable.elf" ]] || { echo "error: this image says it is $DISC, but the installer did not find that game in it: is it patched?" >&2; exit 1; }
  echo "    your disc: $DISC"
  # Every time, so that a newer kit's recompiler is used: it writes only the files that change, and only those are compiled again.
  step game-code inside "python3 games/mhfu/tools/prepare.py --iso /iso/image.iso --exe /work/build/player/games/$DISC/executable.elf --tools build/launcher --region $DISC"
  step dependencies bash "$ROOT/toolchain/fetch-deps.sh" sdk
  step sdk "$B" sdk
  step module "$B" module "$DISC"
  cat <<END

Your game module: ps5/build-code-$DISC/mhfu-$DISC.so
It is made from your disc: keep it to yourself.
Onto the console (its address in tools/local.env, see ps5/README.md):
  ps5/tools/push-game.sh $DISC "$ISO" build/player/games/$DISC/executable.elf
  ps5/tools/push-module.sh $DISC
END
  exit
fi
step dependencies bash "$ROOT/toolchain/fetch-deps.sh"
step graphics-driver "$B" radv
[[ -f "$ROOT/kit-version.txt" ]] && export MHF_BUILD_ID="${MHF_BUILD_ID:-$(cat "$ROOT/kit-version.txt")}"
ID="${MHF_TITLE_ID:-PPSA20011}"
MHF_DISC="" MHF_MODULE=1 step app "$B" title game
step package-check python3 "$ROOT/ps5/tools/check_package.py" "$ROOT/ps5/game/build-module/app/$ID"

cat <<END

Your app: ps5/game/build-module/app/$ID
Onto the console (its address in tools/local.env, see ps5/README.md):
  MHF_MODULE=1 ps5/tools/deploy.sh ps5/game
  ps5/tools/push-game.sh <your image.iso>     or copy the .iso in any other way, to /data/mhforever/games/ or a USB drive
END
