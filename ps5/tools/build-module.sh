#!/usr/bin/env bash
# build-module.sh <DISC_ID>: the PS5 game module, the recompiled code of the player's own disc as a file for the title that
# holds none (MHF_MODULE=1 build-title.sh). Runs in the build container, as build-title.sh does.
#   MHF_GENERATED=<folder>   the code from games/mhfu/tools/prepare.py (default mhforever/user_data/generated/<DISC_ID>)
#     → ps5/build-code-<DISC_ID>/mhfu-<DISC_ID>.so, for /data/mhforever/games/<DISC_ID>/ on the console
# It is made from the player's disc: never give it away, never commit it.
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DISC="${1:?usage: build-module.sh <DISC_ID>}"
case "$DISC" in ULUS10391|ULES01213) ;; *) echo "error: $DISC: not a release this port builds (ULUS10391, ULES01213)" >&2; exit 1 ;; esac
GENERATED="${MHF_GENERATED:-$(cd "$ROOT/.." && pwd)/mhforever/user_data/generated/$DISC}"
[[ -f "$GENERATED/mhfu_programs.cpp" ]] || { echo "error: no recompiled code at $GENERATED" >&2; exit 1; }
[[ "$(basename "$GENERATED")" == "$DISC" ]] || { echo "error: $GENERATED is not a folder named $DISC" >&2; exit 1; }
export PS5_PAYLOAD_SDK="${PS5_PAYLOAD_SDK:-${PS5_VULKAN_DIR:?}/.deps/native/ps5-payload-sdk}"
CM="$ROOT/build-code-$DISC"
REGION="$(bash "$ROOT/tools/region-data.sh" "$DISC")"
cmake -G Ninja -S "$ROOT" -B "$CM" -DCMAKE_TOOLCHAIN_FILE="$ROOT/../toolchain/ps5.cmake" -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DMHF_PS5_MODULE_ONLY=ON -DMHF_MHFU_MODULE=ON -DMHF_MHFU_DISC="$DISC" -DMHF_MHFU_REGION_DATA="$REGION" -DMHF_MHFU_GENERATED="$GENERATED" >/dev/null
nice -n 19 cmake --build "$CM" -j "${JOBS:-8}" --target mhfu_module
cp "$CM/mhforever/games/mhfu/mhfu-$DISC.so" "$CM/mhfu-$DISC.so"
echo "game module: $CM/mhfu-$DISC.so ($(du -h "$CM/mhfu-$DISC.so" | cut -f1))"
