#!/bin/bash
# The ad hoc test that ctest skips (psp_adhocctl_server) against the reference server, all on loopback in containers without a
# network: directly, through MHForever's fault proxy, and with 45 s of silence (the server drops who is silent for 30 s).
#   toolchain/adhoc-test.sh [linux-clang-asan|linux-clang]    build it first: toolchain/b.sh asan (or pc)
# The server's source (pinned as in mhforever/scripts/test_adhoc_local.sh) is fetched once into build/aemu-server.
set -u; cd "$(dirname "$0")/.."; R=$PWD; B=${1:-linux-clang-asan}; SRC=$R/build/aemu-server; LOG=$R/build/log
REV=$(grep -oE '[0-9a-f]{40}' mhforever/scripts/test_adhoc_local.sh | head -1)
RUN="docker run --rm --platform linux/amd64 --network none"
mkdir -p "$LOG"
if [ "$(git -C "$SRC" rev-parse HEAD 2>/dev/null)" != "$REV" ] || [ ! -d "$SRC/.git" ]; then
  [ -e "$SRC" ] && { echo "$SRC is another version: move it away"; exit 1; }
  git init -q "$SRC" && git -C "$SRC" fetch -q --depth=1 https://github.com/Kethen/aemu_postoffice "$REV" && git -C "$SRC" checkout -q --detach FETCH_HEAD || exit 1
fi
if [ ! -x "$SRC/server_cpp/aemu_postoffice" ]; then
  $RUN -v "$SRC":/srv -w /srv/server_cpp mhforever-ps5-build:3 bash build_linux.sh > "$LOG/adhoc-server.log" 2>&1 || { tail -5 "$LOG/adhoc-server.log"; exit 1; }
fi
one() { # name, port, environment
  $RUN -v "$R":/work:ro -v "$SRC":/srv:ro mhforever-ps5-build:3 bash -c "cp -r /srv/server_cpp /tmp/s && cd /tmp/s && sed -i 's/::FFFF:0.0.0.0/::FFFF:127.0.0.1/; s/\"adhocctl_enable_chat\":false/\"adhocctl_enable_chat\":true/' config.json
    grep -q 'enable_chat\":true' config.json || { echo 'the server relays no chat, which the test checks'; exit 1; }
    ./aemu_postoffice > /dev/null 2>&1 & python3 /work/mhforever/scripts/adhoc_fault_proxy.py > /dev/null 2>&1 & sleep 2
    T=\$(find /work/mhforever/build/$B -name test_adhocctl_server -type f); [ -n \"\$T\" ] || { echo 'not built'; exit 1; }
    MHF_ADHOC_TEST_STRICT=1 MHF_ADHOC_TEST_JITTER=1 $3 MHF_ADHOC_TEST_SERVER=127.0.0.1:$2 timeout 150 \$T" > "$LOG/adhoc-$1.log" 2>&1
  local r=$?; echo "$1: $([ $r = 0 ] && echo passed || echo "FAILED ($r), $LOG/adhoc-$1.log")"; return $r
}
one direct 27312 "" & a=$!; one faults 27322 "" & b=$!; one silence 27312 MHF_ADHOC_TEST_KEEPALIVE=1 & c=$!
f=0; wait $a || f=1; wait $b || f=1; wait $c || f=1; exit $f
