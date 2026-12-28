#!/usr/bin/env bash
# ps5/tools/push-game.sh <image.iso>: copies the player's own disc image to the player's own console over FTP
# (/data/mhforever/games/<DISC_ID>/image.iso) and checks its size there; the app does the rest. For a build with a game module made on
# this machine (toolchain/make-app.sh --module): push-game.sh <DISC_ID> <image.iso> <executable.elf>. These files never go into a
# package, a commit or a log.
#   PS5_FTP=ftp://<console IP>:2121, from the environment or tools/local.env (not committed)
set -euo pipefail
if [[ $# == 1 && -f "$1" ]]; then
  source "$(dirname "$0")/disc-id.sh"
  set -- "$(disc_id "$1")" "$1"
  [[ -n "$1" ]] || exit 1
fi
[[ ( $# == 2 || ( $# == 3 && -f "$3" ) ) && -f "$2" ]] || { echo "usage: ps5/tools/push-game.sh <image.iso>" >&2; exit 1; }
source "$(dirname "$0")/ftp.sh"
DEST="/data/mhforever/games/$1"
send() { # <local file> <name on the console>: the image is skipped when the console already has one of its size
  local size remote
  size=$(wc -c < "$1" | tr -d ' ')
  remote=$(curl -sS --max-time 30 -I "$FTP$DEST/$2" 2>/dev/null | awk '/Content-Length/ {print $2}' | tr -d '\r' || true)
  if [[ "$remote" == "$size" && "$2" != executable.elf ]]; then echo "   $2: already there ($size bytes)"; return; fi
  curl -sS --ftp-create-dirs --max-time 3600 -T "$1" "$FTP$DEST/$2"
  remote=$(curl -sS --max-time 30 -I "$FTP$DEST/$2" | awk '/Content-Length/ {print $2}' | tr -d '\r')
  [[ "$remote" == "$size" ]] || { echo "   MISMATCH $2: local $size, console ${remote:-?}" >&2; exit 1; }
  echo "   $2: sent and verified ($size bytes)"
}
[[ $# == 2 ]] || send "$3" executable.elf
send "$2" image.iso
