#!/usr/bin/env bash
# Fetch the logs and screenshots of the runs started by scripts/deploy-windows.sh (logs\<time>-<label>\ on the Windows machine) and say
# whether the game is still running there.
#
#   scripts/fetch-windows-logs.sh [--host win] [--dest ps3win] [--out DIR] [--saves]
#
#   --out DIR   where to put them (default ~/.local/share/ps3recomp/windows-logs); one folder per run
#   --saves     also list the guest save folders of user\ (a directory listing, not the contents)
#
# Screenshots are pictures of the game: never commit them.
set -euo pipefail
host=win; dest=ps3win; out="${XDG_DATA_HOME:-$HOME/.local/share}/ps3recomp/windows-logs"; saves=0
while [ $# -gt 0 ]; do
  case "$1" in
    --host) host="$2"; shift 2 ;;
    --dest) dest="$2"; shift 2 ;;
    --out) out="$2"; shift 2 ;;
    --saves) saves=1; shift ;;
    -h|--help) sed -n '2,10p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done
mkdir -p "$out"
if ssh "$host" "Get-Process ps3-game -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Id" | grep -q '[0-9]'; then
  echo "[logs] the game is still running on $host: the logs below are partial"
fi
for attempt in 1 2 3; do
  rsync -az "$host:$dest/logs/" "$out/" && break
  [ "$attempt" = 3 ] && { echo "[logs] the transfer failed three times" >&2; exit 1; }
  sleep 3
done
if [ "$saves" = 1 ]; then ssh "$host" "Get-ChildItem -Recurse '$dest/user/hdd0/home/00000001/savedata' | Select-Object FullName,Length,LastWriteTime | Format-Table -AutoSize -Wrap | Out-String -Width 200"; fi
echo "[logs] in $out:"; ls -1 "$out" | tail -8
