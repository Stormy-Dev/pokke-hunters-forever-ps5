# Sourced by deploy.sh, push-module.sh and push-game.sh: the console's address and a curl that does not say it.
#   PS5_FTP=ftp://<console IP>:2121, from the environment or tools/local.env (not committed)
_env="$(dirname "${BASH_SOURCE[0]}")/../../tools/local.env"
[[ -f "$_env" ]] && source "$_env"
FTP="${PS5_FTP:?set PS5_FTP=ftp://<console IP>:2121 (environment or tools/local.env)}"
FTP="${FTP%$'\r'}" # written with a Windows editor
FTP="${FTP%/}"
_host="${FTP#*://}"; _host="${_host%%/*}"; _host="${_host##*@}"; _host="${_host%:*}"
# What curl has to say (its messages name the console), with <PS5> for the address; its output and result are its own.
curl() {
  local said rc=0
  { said=$(command curl "$@" 2>&1 >&3 3>&-) || rc=$?; } 3>&1
  if [[ -n "$said" ]]; then
    said="${said//"$_host"/<PS5>}"
    printf '%s\n' "$said" | sed -E 's/([0-9]{1,3}\.){3}[0-9]{1,3}/<PS5>/g' >&2
  fi
  return $rc
}
