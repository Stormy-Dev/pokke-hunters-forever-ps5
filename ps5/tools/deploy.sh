#!/usr/bin/env bash
# ps5/tools/deploy.sh <title folder>: copies <title>/build/app/<titleId> to the console over FTP
# (/data/homebrew/<titleId>/) and checks every file's size on the console afterwards. Touches
# nothing else on the PS5. MHF_DISC=<DISC_ID> takes <title>/build-<DISC_ID> (build-title.sh), with MHF_MODULE=1
# <title>/build-module-<DISC_ID>, whose game module push-module.sh brings; MHF_MODULE=1 alone takes <title>/build-module, for
# both releases.
#   PS5_FTP=ftp://<console IP>:2121, from the environment or tools/local.env (not committed)
set -euo pipefail
[[ $# == 1 && -f "$1/sce_sys/param.json" ]] || { echo "usage: ps5/tools/deploy.sh <title folder>" >&2; exit 1; }
HERE="$(cd "$1" && pwd)"
source "$(dirname "$0")/ftp.sh"
[[ "${MHF_MODULE:-}" == 0 ]] && MHF_MODULE=""
TITLE_ID="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$HERE/sce_sys/param.json")"
TITLE_ID="${MHF_TITLE_ID:-$TITLE_ID}" # as for build-title.sh
APP="$HERE/build${MHF_MODULE:+-module}${MHF_DISC:+-$MHF_DISC}/app/$TITLE_ID"; DEST="/data/homebrew/$TITLE_ID"
[[ -f "$APP/eboot.bin" ]] || { echo "no build at $APP (toolchain/b.sh title ${HERE##*/})" >&2; exit 1; }
# What build-title.sh says it built there: a title with the code linked in must not go out as the one without, or the other way.
SETTING="$APP/../../setting.txt"; want="module=${MHF_MODULE:+1} disc=${MHF_DISC:-}"
have="$(cat "$SETTING" 2>/dev/null || true)"
if [[ "$have" != "$want" && ( -n "$have" || -n "${MHF_MODULE:-}" ) ]]; then
  echo "the build at $APP is not what was asked for: asked \"$want\", built \"${have:-unknown, or its last build failed}\"" >&2; exit 1
fi
cd "$APP"
# A title that ran keeps eboot.bin busy until the console lets go of it (overwriting gives 550);
# renaming works, so the old one is moved aside first and removed after the new one is checked.
curl -sS --max-time 20 "$FTP/" -Q "RNFR $DEST/eboot.bin" -Q "RNTO $DEST/eboot.old" -o /dev/null 2>/dev/null || true
find . -type f | sed 's|^\./||' | sort | while read -r f; do
  curl -sS --ftp-create-dirs --max-time 300 -T "$f" "$FTP$DEST/$f"
  echo "   sent $f ($(wc -c < "$f" | tr -d ' ') bytes)"
done
# verify sizes as the console reports them
bad=0
while read -r f; do
  local_size=$(wc -c < "$f" | tr -d ' ')
  remote_size=$(curl -sS --max-time 30 -I "$FTP$DEST/$f" | awk '/Content-Length/ {print $2}' | tr -d '\r')
  if [[ "$remote_size" != "$local_size" ]]; then echo "   MISMATCH $f: local $local_size, console ${remote_size:-?}"; bad=1; fi
done < <(find . -type f | sed 's|^\./||' | sort)
[[ $bad == 0 ]] && { curl -sS --max-time 20 "$FTP/" -Q "DELE $DEST/eboot.old" -o /dev/null 2>/dev/null || true; } && echo "   verified: every file on the console has its size ($DEST, build $(cat build-id.txt))"
exit $bad
