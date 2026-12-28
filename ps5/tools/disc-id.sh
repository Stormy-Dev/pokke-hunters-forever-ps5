# Sourced by push-game.sh and toolchain/make-app.sh.
# disc_id <image.iso>: the release's number, from near the image's beginning; says what is wrong with an image that is none of ours.
disc_id() {
  local found
  case "$(head -c 4 "$1" | LC_ALL=C tr -cd 'A-Z')" in
    CISO | ZISO) echo "error: this image is compressed (CSO or ZSO): convert it to a plain .iso first" >&2; return 1 ;;
  esac
  found="$(head -c 4194304 "$1" | LC_ALL=C grep -aoE 'UL[A-Z]{2}-?[0-9]{5}' | head -1 | tr -d - || true)"
  case "$found" in
    ULUS10391 | ULES01213) echo "$found" ;;
    *) echo "error: this port needs a disc image (.iso) of Freedom Unite from Europe (ULES01213) or North America (ULUS10391); this file is ${found:-no PSP disc image}" >&2; return 1 ;;
  esac
}
