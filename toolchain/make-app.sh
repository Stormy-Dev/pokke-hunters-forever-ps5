#!/usr/bin/env bash
# From your own disc image to the PS5 app, in one go. Everything runs in Docker containers and stays on this machine.
#   toolchain/make-app.sh <image.iso>
# What is done already is not done again, so a run that was interrupted goes on where it stopped.
#   JOBS=<n>   compile jobs at a time (default 8; fewer if Docker runs out of memory)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; B="$ROOT/toolchain/b.sh"
[[ $# == 1 && -f "$1" ]] || { echo "usage: toolchain/make-app.sh <image.iso>" >&2; exit 1; }
ISO="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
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
case "$(head -c 4 "$ISO" | LC_ALL=C tr -cd 'A-Z')" in
  CISO | ZISO) echo "error: this image is compressed (CSO or ZSO): convert it to a plain .iso first" >&2; exit 1 ;;
esac
# The disc's own number, near the image's beginning: a wrong image is told now, not after the long steps.
FOUND="$(head -c 4194304 "$ISO" | LC_ALL=C grep -aoE 'UL[A-Z]{2}-?[0-9]{5}' | head -1 | tr -d - || true)"
case "$FOUND" in
  ULUS10391 | ULES01213) ;;
  *) echo "error: this port needs a disc image (.iso) of Freedom Unite from Europe (ULES01213) or North America (ULUS10391); this file is ${FOUND:-no PSP disc image}" >&2; exit 1 ;;
esac
for c in git curl python3 docker; do command -v "$c" > /dev/null || { echo "error: $c is not installed" >&2; exit 1; }; done
docker info > /dev/null 2>&1 || { echo "error: Docker is not running, or you may not use it (Linux: sudo usermod -aG docker \$USER, then log in again)" >&2; exit 1; }
[[ "$ISO" != *:* && "$ROOT" != *:* ]] || { echo "error: Docker cannot take a ':' in a path: rename the image or its folder" >&2; exit 1; }
(( $(docker info -f '{{.MemTotal}}') > 7000000000 )) || echo "warning: Docker has less than 7 GB of memory; if a compiler is killed: JOBS=2 toolchain/make-app.sh ..." >&2
FREE=$(df -Pk "$ROOT" | awk 'NR==2 {print int($4 / 1048576)}')
[[ -d "$ROOT/third_party" ]] || (( FREE >= 30 )) || echo "warning: only $FREE GB free, a first build needs about 30" >&2

docker image inspect "$BASE" > /dev/null 2>&1 || step base-image "$B" base
docker image inspect "$IMG" > /dev/null 2>&1 || step build-image "$B" image
# MHForever's installer and recompiler, first: they tell whether the image is the right one before the long steps
step tools inside 'cmake --preset linux-clang -B build/launcher -DMHF_BUILD_LAUNCHER=ON -DMHF_BUILD_TESTS=OFF &&
  cmake --build build/launcher -j$JOBS --target mhf_launcher_cli mhf_recomp mhfu_extract_overlays'
# (What the containers wrote belongs to root on Linux: a container removes it and marks it, too.)
step clean-up inside 'rm -rf /work/build/player/games /work/build/player/launcher.json' # an installation from before, perhaps of another disc
step game-program inside 'build/launcher/launcher/MHForever-cli --install /iso/image.iso --in-place'
DISC="$(ls "$DATA/games")"
case "$DISC" in
  ULUS10391 | ULES01213) echo "    your disc: $DISC" ;;
  *) echo "error: this port builds Freedom Unite from Europe (ULES01213) or North America (ULUS10391), not ${DISC:-this image}" >&2; exit 1 ;;
esac
# Every time, so that a newer kit's recompiler is used: it writes only the files that change, and only those are compiled again.
step game-code inside "python3 games/mhfu/tools/prepare.py --iso /iso/image.iso --exe /work/build/player/games/$DISC/executable.elf --tools build/launcher --region $DISC"
step dependencies bash "$ROOT/toolchain/fetch-deps.sh"
step graphics-driver "$B" radv
[[ -f "$ROOT/kit-version.txt" ]] && export MHF_BUILD_ID="${MHF_BUILD_ID:-$(cat "$ROOT/kit-version.txt")}"
MHF_DISC="$DISC" step app "$B" title game

cat <<END

Your app: ps5/game/build-$DISC/app/PPSA20011
It holds code made from your disc: keep it to yourself.
Onto the console (its address in tools/local.env, see ps5/README.md):
  ps5/tools/push-game.sh $DISC "$ISO" build/player/games/$DISC/executable.elf
  MHF_DISC=$DISC ps5/tools/deploy.sh ps5/game
END
