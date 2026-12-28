#!/usr/bin/env bash
# ps5/tools/push-module.sh <DISC_ID> [module.so]: copies the player's own game module (build-module.sh) to the player's own
# console over FTP, beside the disc image, and checks its size there. The old one stays until the new one is there whole.
#   PS5_FTP=ftp://<console IP>:2121, from the environment or tools/local.env (not committed)
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
[[ $# == 1 || $# == 2 ]] || { echo "usage: ps5/tools/push-module.sh <DISC_ID> [module.so]" >&2; exit 1; }
case "$1" in ULUS10391|ULES01213) ;; *) echo "$1: not a release this port plays (ULUS10391, ULES01213)" >&2; exit 1 ;; esac
FILE="${2:-$HERE/../build-code-$1/mhfu-$1.so}"
[[ -f "$FILE" ]] || { echo "no game module at $FILE (toolchain/b.sh module $1)" >&2; exit 1; }
[[ "$(tail -c 16 "$FILE" | head -c 7)" == MHFSEAL ]] || { echo "$FILE is no finished game module" >&2; exit 1; }
source "$HERE/ftp.sh"
DEST="/data/mhforever/games/$1/mhfu-$1.so"; size=$(wc -c < "$FILE" | tr -d ' ')
size_of() { { curl -sS --max-time 30 -I "$FTP$1" || true; } | awk '/Content-Length/ {print $2}' | tr -d '\r'; }
ask() { curl -sS --max-time 20 "$FTP/" "$@" -o /dev/null; }
check() { local there; there=$(size_of "$1"); [[ "$there" == "$size" ]] || { echo "MISMATCH $1: local $size, console ${there:-?}" >&2; return 1; }; }
curl -sS --ftp-create-dirs --max-time 600 -T "$FILE" "$FTP$DEST.new"
check "$DEST.new"
# Over the old one; where the server will not do that, the old one steps aside and comes back if the new one does not take its place.
if ! ask -Q "RNFR $DEST.new" -Q "RNTO $DEST" 2>/dev/null; then
  ask -Q "DELE $DEST.old" 2>/dev/null || true
  ask -Q "RNFR $DEST" -Q "RNTO $DEST.old" 2>/dev/null || true
  if ! ask -Q "RNFR $DEST.new" -Q "RNTO $DEST"; then
    ask -Q "RNFR $DEST.old" -Q "RNTO $DEST" 2>/dev/null || true
    echo "the new module could not take its place, the old one stays" >&2; exit 1
  fi
  ask -Q "DELE $DEST.old" 2>/dev/null || true
fi
check "$DEST"
echo "sent and verified: $DEST ($size bytes)"
