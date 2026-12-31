#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# In the build container, after PS5_Vulkan/tools/test-videoout-wsi.sh built RADV's host model into VIDEOOUT_TEST_WORK:
# HDR10 is offered only where the title declares it (param.json, attribute 0x20000000) and the display takes it.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
work=${VIDEOOUT_TEST_WORK:?}
cc -std=gnu11 -O1 -g -Wall -Wextra -I"${PS5_VULKAN_DIR:?}/tests/videoout" "$here/test_videoout_hdr.c" -lvulkan -o "$work/test_videoout_hdr"
export VK_DRIVER_FILES="$work/radv_host_icd.json" VK_ICD_FILENAMES="$work/radv_host_icd.json" MESA_VK_VIDEOOUT_HOST_LOG=1
mkdir -p /app0/sce_sys
run() { # attribute, what the display takes, what is expected
    printf '{\n  "attribute": %s,\n  "attribute2": 0,\n  "attribute3": 524352\n}\n' "$1" > /app0/sce_sys/param.json
    log="$work/hdr-$1-$2.log"
    MESA_VK_VIDEOOUT_HOST_HDR=$2 timeout 300 "$work/test_videoout_hdr" "$3" 2> "$log" || { tail -5 "$log" >&2; exit 1; }
    want=1; [[ $3 == hdr ]] && want=2
    [[ $(grep -c 'register set .*: 0x00000000' "$log") == "$want" ]] || { echo "attribute $1, display $2: sets"; cat "$log"; exit 1; }
    [[ $(grep -c 'videoout-host: flip' "$log") == $((want * 8)) ]] || { echo "attribute $1, display $2: flips"; exit 1; }
    echo "attribute $1, display $2: $3, $want set(s), $((want * 8)) flips"
}
run 0 0 sdr
run 0 1 sdr
run 536870912 0 sdr
run 536870912 1 hdr
rm -r /app0/sce_sys
