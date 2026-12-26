#!/bin/sh
# Assembles the input ps3-gen and ps3-run read (docs/INPUT.md) from two folders the player already has:
#   --disc  <dir>   the game folder of the disc contents (PS3_GAME, or PS3_GM01 of a bundle disc): PARAM.SFO, ICON0.PNG... and USRDIR with the data files
#   --plain <dir>   the decrypted executable and modules: EBOOT.elf and the *.prx (searched below this folder, any layout)
#   --out   <dir>   result: <out>/PS3_GAME/{PARAM.SFO, ICON0.PNG..., USRDIR/EBOOT.elf, USRDIR/MODULE/*.prx, USRDIR/<data folders of the disc as links>}
#                   (a game may read PS3_GAME/ICON0.PNG itself, e.g. to install its game data)
# Nothing is decrypted or read here; the plain files come from a third-party tool run by the player (see docs/INPUT.md).
# --copy copies the data folders instead of linking them (needed to move the result to another machine without the disc folder).
set -eu
disc= plain= out= copy=0
while [ $# -gt 0 ]; do
  case "$1" in
    --disc) disc=$2; shift 2 ;;
    --plain) plain=$2; shift 2 ;;
    --out) out=$2; shift 2 ;;
    --copy) copy=1; shift ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done
[ -n "$disc" ] && [ -n "$plain" ] && [ -n "$out" ] || { echo "usage: $0 --disc <PS3_GAME dir of the disc> --plain <dir with EBOOT.elf and *.prx> --out <dir> [--copy]" >&2; exit 2; }
[ -f "$disc/PARAM.SFO" ] || { echo "$disc/PARAM.SFO not found" >&2; exit 1; }
eboot=$(find "$plain" -name EBOOT.elf -type f | head -n 1)
[ -n "$eboot" ] || { echo "no EBOOT.elf below $plain (plain ELF expected, not EBOOT.BIN)" >&2; exit 1; }
disc=$(cd "$disc" && pwd)
mkdir -p "$out/PS3_GAME/USRDIR/MODULE"
for d in "$disc"/*; do
  b=$(basename "$d")
  [ "$b" = USRDIR ] && continue
  rm -rf "$out/PS3_GAME/$b"
  if [ "$copy" = 1 ]; then cp -a "$d" "$out/PS3_GAME/$b"; else ln -s "$d" "$out/PS3_GAME/$b"; fi
done
cp "$eboot" "$out/PS3_GAME/USRDIR/EBOOT.elf"
n=0
for p in $(find "$plain" -name '*.prx' -type f | tr ' ' '?'); do
  p=$(printf '%s' "$p" | tr '?' ' ')
  cp "$p" "$out/PS3_GAME/USRDIR/MODULE/$(basename "$p")"
  n=$((n + 1))
done
for d in "$disc"/USRDIR/*; do
  b=$(basename "$d")
  case "$b" in EBOOT.BIN|MODULE|EBOOT.elf) continue ;; esac
  rm -rf "$out/PS3_GAME/USRDIR/$b"
  if [ "$copy" = 1 ]; then cp -a "$d" "$out/PS3_GAME/USRDIR/$b"; else ln -s "$d" "$out/PS3_GAME/USRDIR/$b"; fi
done
echo "prepared $out/PS3_GAME: EBOOT.elf + $n modules"
