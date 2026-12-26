#!/bin/sh
# Runs route scripts (scripts/routes/) one after the other, headless, on one user-data folder, so a later route sees the saves of the earlier one.
#
#   scripts/run-routes.sh --exe <ps3-game> --game <PS3_GAME> --out <dir> [--seed <user-data dir>] [--time-scale N] [--args "..."] ROUTE.txt...
#
# <out>/user is the user-data folder (copied from --seed the first time, else empty); every route writes its log and screenshots to
# <out>/<route name>/ (the routes name their screenshots relative to the folder the run starts in). Wrap it in `flock`/`nice` as the machine requires.
# The exit status is the first non-zero status of a route (3: a wait of the route timed out).
set -u
exe= game= out= seed= scale=4 extra=
while [ $# -gt 0 ]; do
  case "$1" in
    --exe) exe=$2; shift 2 ;;
    --game) game=$2; shift 2 ;;
    --out) out=$2; shift 2 ;;
    --seed) seed=$2; shift 2 ;;
    --time-scale) scale=$2; shift 2 ;;
    --args) extra=$2; shift 2 ;;
    --) shift; break ;;
    -*) echo "unknown option $1" >&2; exit 2 ;;
    *) break ;;
  esac
done
[ -n "$exe" ] && [ -n "$game" ] && [ -n "$out" ] && [ $# -gt 0 ] || { echo "usage: $0 --exe <ps3-game> --game <PS3_GAME> --out <dir> [--seed <user dir>] [--time-scale N] [--args \"...\"] ROUTE.txt..." >&2; exit 2; }
exe=$(realpath "$exe"); game=$(realpath "$game"); mkdir -p "$out"; out=$(cd "$out" && pwd)
if [ ! -d "$out/user" ]; then
  if [ -n "$seed" ]; then cp -a "$seed" "$out/user"; else mkdir -p "$out/user"; fi
fi
status=0
for r in "$@"; do
  name=$(basename "$r" .txt)
  r=$(realpath "$r")
  mkdir -p "$out/$name/shots"
  echo "[run-routes] $name"
  # shellcheck disable=SC2086
  (cd "$out/$name" && "$exe" "$game" --headless --pad-clock flips --time-scale "$scale" --user-dir "$out/user" --script "$r" --exit-after 6000 $extra > run.log 2>&1)
  rc=$?
  echo "[run-routes] $name exit $rc"
  [ "$status" = 0 ] && status=$rc
done
exit $status
