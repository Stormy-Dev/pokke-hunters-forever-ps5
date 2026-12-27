#!/usr/bin/env bash
# ps5/tools/push-game.sh <DISC_ID> <image.iso> <executable.elf>: copies the player's own files to the player's own
# console over FTP (/data/mhforever/games/<DISC_ID>/image.iso and executable.elf) and checks their sizes there. The
# executable is the one MHForever's installer prepared from that image (MHForever-cli --install). These files never go
# into a package, a commit or a log.
#   PS5_FTP=ftp://<console IP>:2121, from the environment or tools/local.env (not committed)
set -euo pipefail
[[ $# == 3 && -f "$2" && -f "$3" ]] || { echo "usage: ps5/tools/push-game.sh <DISC_ID> <image.iso> <executable.elf>" >&2; exit 1; }
[[ -f "$(dirname "$0")/../../tools/local.env" ]] && source "$(dirname "$0")/../../tools/local.env"
FTP="${PS5_FTP:?set PS5_FTP=ftp://<console IP>:2121 (environment or tools/local.env)}"
FTP="${FTP%$'\r'}" # written with a Windows editor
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
send "$3" executable.elf
send "$2" image.iso
