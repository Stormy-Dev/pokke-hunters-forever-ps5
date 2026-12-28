#!/usr/bin/env bash
# region-data.sh <DISC_ID> [DISC_ID]...: makes mhfu_region_data.hpp from MHForever's region map, without a disc, with a tool built
# for this machine (ps5/build-host), and prints the folder it is in. With several releases it is the header of a program that
# chooses one when it starts. For the builds with a game module, which are cross builds.
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"; MHF="$(cd "$ROOT/../mhforever" && pwd)"; HOST="$ROOT/build-host"
[[ $# -ge 1 ]] || { echo "usage: region-data.sh <DISC_ID> [DISC_ID]..." >&2; exit 1; }
MAPS=(); for disc in "$@"; do
    MAPS+=("$MHF/games/mhfu/regions/$disc/symbols.toml"); [[ -f "${MAPS[${#MAPS[@]}-1]}" ]] || { echo "error: no region map for $disc in $MHF" >&2; exit 1; }
done
OUT="$HOST/region/$1"; [[ $# == 1 ]] || OUT="$HOST/region/choice"
{
    cmake -G Ninja -S "$MHF" -B "$HOST" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DMHF_GAMES=mhfu -DMHF_MHFU_MODULE=ON \
        -DMHF_WITH_SDL=OFF -DMHF_VULKAN=OFF -DMHF_BUILD_TESTS=OFF -DMHF_BUILD_LAUNCHER=OFF
    cmake --build "$HOST" -j "${JOBS:-8}" --target mhfu_test_region_data
    if [[ $# == 1 ]]; then "$HOST/games/mhfu/mhfu_test_region_data" "${MAPS[0]}" "$OUT" "$1"
    else "$HOST/games/mhfu/mhfu_test_region_data" --choice "$OUT" "${MAPS[@]}"; fi
} > "$ROOT/region-data.log" 2>&1 || { tail -20 "$ROOT/region-data.log" >&2; exit 1; }
rm -f "$ROOT/region-data.log"
echo "$OUT"
