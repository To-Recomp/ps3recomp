#!/usr/bin/env bash
# Send a Windows pack (scripts/build-windows.sh) and, once, the player's game to a Windows machine over SSH, then run the game there and
# wait for it to end. Needs an SSH alias for the machine (default `win`, PowerShell as the remote shell) and rsync on both sides.
#
#   scripts/deploy-windows.sh [--pack DIR] [--game DIR] [--host win] [--dest ps3win] [--label NAME] [--minutes N] [--script FILE] [--fresh-user]
#                             [--no-send] [--no-start] [--] [ps3-game arguments...]
#
#   --pack DIR     the folder holding ps3-game.exe (build-windows.sh --out); sent to <dest>/
#   --game DIR     the player's PS3_GAME folder: sent to <dest>/game/PS3_GAME (rsync: only what changed; several GB the first time)
#   --host H       the SSH alias (default win)
#   --dest D       folder on the Windows machine, relative to the user's home (default ps3win). Not C:\...: rsync would read that as a host name.
#   --label NAME   a word in the log folder's name (default windows)
#   --minutes N    the run is ended after N minutes whatever the game does (default 10; 0: no limit)
#   --script FILE  a test script (ps3-run --script): the folder it is in (the files it `include`s are next to it) is sent to <dest>/scripts/ and the script is
#                  passed as `--script {HOME}\scripts\<name>`
#   --fresh-user   delete the user data (saves) on the Windows machine before the run
#   --no-send      only run: what is on the machine is already what to run
#   --no-start     only send
#   arguments      after `--`: the options of ps3-game (see `ps3-run` usage); {HOME} {GAME} {USER} {RUN} are replaced on the machine
#                  (packaging/windows/run-ps3.ps1); relative paths are relative to the run's folder, so `--screenshot 60 shots\title.png` is kept
#
# The game runs inside the SSH session (packaging/windows/run-ps3.ps1), headless: it needs no logged-in desktop and does not touch the one
# there is (OpenGL works from a hidden window in an SSH session on the NVIDIA driver). The session lasts as long as the run: a process started
# from it does not survive the disconnect, so this script returns when the game has ended (or --minutes passed). Fetch the logs and
# screenshots with scripts/fetch-windows-logs.sh. The pack holds the translated game and the game folder is the player's: they stay on the
# owner's machines, never commit or share them.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
pack=; game=; host=win; dest=ps3win; label=windows; minutes=10; script=; fresh=; send=1; start=1; args=()
while [ $# -gt 0 ]; do
  case "$1" in
    --pack) pack="$2"; shift 2 ;;
    --game) game="$2"; shift 2 ;;
    --host) host="$2"; shift 2 ;;
    --dest) dest="$2"; shift 2 ;;
    --label) label="$2"; shift 2 ;;
    --minutes) minutes="$2"; shift 2 ;;
    --script) script="$2"; shift 2 ;;
    --fresh-user) fresh=-FreshUser; shift ;;
    --no-send) send=0; shift ;;
    --no-start) start=0; shift ;;
    --) shift; args=("$@"); break ;;
    -h|--help) sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done
# rsync to the Windows side now and then fails on its first connection ("safe_write failed"): repeat, it only sends what is missing.
rsync_retry() { local n; for n in 1 2 3; do nice -n 19 rsync "$@" && return 0; sleep 3; done; return 1; }
case "$dest" in [A-Za-z]:*|/*) echo "--dest is relative to the Windows home, not '$dest'" >&2; exit 2 ;; esac
if [ "$send" = 1 ]; then
  [ -n "$pack" ] && [ -f "$pack/ps3-game.exe" ] || { echo "--pack must hold ps3-game.exe" >&2; exit 2; }
  ssh "$host" "New-Item -ItemType Directory -Force '$dest/scripts','$dest/game' | Out-Null"
  rsync_retry -az --partial "$pack/ps3-game.exe" "$here"/packaging/windows/*.ps1 "$host:$dest/"
  if [ -n "$game" ]; then
    [ -f "$game/USRDIR/EBOOT.elf" ] || { echo "$game has no USRDIR/EBOOT.elf (a decrypted PS3_GAME folder)" >&2; exit 2; }
    rsync_retry -aL --partial --info=stats1 "$game"/ "$host:$dest/game/PS3_GAME/"
  fi
  echo "[deploy] sent to $host:$dest"
fi
[ "$start" = 1 ] || exit 0
tmp="$(mktemp)"; trap 'rm -f "$tmp"' EXIT
if [ -n "$script" ]; then
  [ -f "$script" ] || { echo "no script $script" >&2; exit 2; }
  rsync_retry -az --include="*.txt" --exclude="*" "$(dirname "$script")/" "$host:$dest/scripts/"
  printf '%s\n' "--script" "{HOME}\\scripts\\$(basename "$script")" >> "$tmp"
fi
printf '%s\n' "${args[@]+"${args[@]}"}" >> "$tmp"
rsync_retry -az "$tmp" "$host:$dest/args.txt"
ssh -o ServerAliveInterval=20 "$host" "Set-Location '$dest'; powershell -NoProfile -ExecutionPolicy Bypass -File run-ps3.ps1 -Label $label -Minutes $minutes $fresh"
echo "[deploy] the run on $host has ended; fetch the logs with scripts/fetch-windows-logs.sh --host $host --dest $dest"
