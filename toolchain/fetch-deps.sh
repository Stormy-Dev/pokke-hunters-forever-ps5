#!/usr/bin/env bash
# Fetches third_party/ (toolchain/THIRD_PARTY.md): each repository at its pinned commit, with this project's changes on
# top (toolchain/patches/). What is there already is checked and left alone.
#   toolchain/fetch-deps.sh         all of it
#   toolchain/fetch-deps.sh sdk     only what the PS5 SDK is made from (enough for a game module)
set -euo pipefail
[[ $# == 0 || "$*" == sdk ]] || { echo "usage: toolchain/fetch-deps.sh [sdk]" >&2; exit 1; }
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; TP="$ROOT/third_party"; mkdir -p "$TP"
MESA=01d70579b8d410d6a482e36c6f184798ae4c83ad
VULKAN=27f6d6174891abf027ecb41cf44dfa91720ad215
SDK=88d6e41ec7ee7e76d871ff14cd78b5cc4c8e5989
SDK_BUILT=b83202be73e930050e00de0f1b4d9ec46c0391bf # the commit PS5_Vulkan builds its SDK from
KIT=c37d87e01a19fd060611db9f99795d1b443fb796

fetch() { # <folder> <url> <commit to check out> [more commits]
  local dir="$TP/$1" url="$2" at="$3" pin; shift 2
  pin="$(git hash-object "$ROOT/toolchain/patches/PS5_Mesa.patch") $*" # what a newer kit may change
  if [[ ! -e "$dir/.git" ]]; then
    [[ ! -e "$dir" ]] || { echo "$dir is there but not a git checkout: move it away" >&2; exit 1; }
    git init -q "$dir.part"; git -C "$dir.part" config core.autocrlf false; git -C "$dir.part" remote add origin "$url"
    for commit in "$@"; do echo "==> ${dir##*/}: ${commit:0:12}"; git -C "$dir.part" fetch -q --depth 1 origin "$commit"; done
    git -C "$dir.part" checkout -q -b mhforever "$at"
    echo "$pin" > "$dir.part/.git/kit-pin"; mv "$dir.part" "$dir"
  elif [[ -f "$dir/.git/kit-pin" && "$(cat "$dir/.git/kit-pin")" != "$pin" ]]; then # fetched by an older kit
    echo "==> ${dir##*/}: updated"
    for commit in "$@"; do git -C "$dir" fetch -q --depth 1 origin "$commit"; done
    git -C "$dir" checkout -q -f -B mhforever "$at"
    rm -f "$dir/ps5-rust-title/host/ps5-native-tool" # built from its sources
    echo "$pin" > "$dir/.git/kit-pin"
  fi
}
rm -rf "$TP"/*.part # half fetched before
[[ "${1:-}" == sdk ]] || fetch PS5_Mesa https://github.com/mpereiraesaa/PS5_Mesa "$MESA"
fetch PS5_Vulkan https://github.com/mpereiraesaa/PS5_Vulkan "$VULKAN"
fetch PS5_PayloadSDK https://github.com/mihawk-99/PS5_PayloadSDK "$SDK" "$SDK_BUILT"
if [[ "${1:-}" == sdk ]]; then echo "the PS5 SDK's sources are complete"; exit 0; fi
fetch RUFFLE5 https://github.com/TheUnwelcomed/RUFFLE5 "$KIT"

# Our change to Mesa as one commit; its dates and names are fixed, so everybody gets the same commit.
if [[ "$(git -C "$TP/PS5_Mesa" rev-parse HEAD)" == "$MESA" ]]; then
  git -C "$TP/PS5_Mesa" reset -q --hard # a run stopped between the next two
  git -C "$TP/PS5_Mesa" apply --index "$ROOT/toolchain/patches/PS5_Mesa.patch"
  GIT_AUTHOR_NAME=kit GIT_AUTHOR_EMAIL=kit@localhost GIT_AUTHOR_DATE='2026-12-22T00:00:00Z' \
  GIT_COMMITTER_NAME=kit GIT_COMMITTER_EMAIL=kit@localhost GIT_COMMITTER_DATE='2026-12-22T00:00:00Z' \
    git -C "$TP/PS5_Mesa" -c commit.gpgsign=false commit -q --no-verify -m "Pokke Hunters Forever: shorter GPU waits, even display"
fi
# PS5_Vulkan builds the Mesa commit it names.
rev="$(git -C "$TP/PS5_Mesa" rev-parse HEAD)"; file="$TP/PS5_Vulkan/tools/build-radv.sh"
if ! grep -q "^mesa_revision=$rev\$" "$file"; then
  sed "s/^mesa_revision=.*/mesa_revision=$rev/" "$file" > "$file.new" && cat "$file.new" > "$file" && rm "$file.new"
fi
echo "third_party/ is complete (Mesa ${rev:0:12})"
