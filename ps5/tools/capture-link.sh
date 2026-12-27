#!/usr/bin/env bash
# RULE_LAUNCH_LINK of a PS5 title (ps5/CMakeLists.txt): writes the link line's objects and archives, one per line,
# absolute, in order, to $1 and stands in for the executable with an empty file. tools/build-title.sh links them.
set -euo pipefail
out="$1"; shift
dir="$PWD"; exe=""; prev=""
: > "$out.tmp"
for a in "$@"; do
  if [[ "$prev" == "-o" ]]; then exe="$a"; fi
  case "$a" in
    *.o|*.obj|*.a) [[ "$a" == /* ]] || a="$dir/$a"; echo "$a" >> "$out.tmp" ;;
  esac
  prev="$a"
done
mv "$out.tmp" "$out"
[[ -n "$exe" ]] && { [[ "$exe" == /* ]] || exe="$dir/$exe"; : > "$exe"; }
