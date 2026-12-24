#!/usr/bin/env bash
# Cross-build the Windows program of a translated game on Linux with Zig (clang, mingw-w64 headers and libraries, SDL2 built from source,
# linked statically): no Visual Studio, no MinGW and no SDL2.dll to ship. The generated C++ is the output of `ps3-gen` (see docs/INPUT.md).
#
#   scripts/build-windows.sh --gen DIR [--work DIR] [--build DIR] [--zig PATH] [--jobs N] [--out DIR]
#
#   --gen DIR    the folder ps3-gen wrote (CMakeLists.txt, modules.cpp, ...)
#   --work DIR   scratch folder: Zig and its cache, the build tree (default /var/tmp/ps3rt-win). Large; delete it when you are done.
#   --build DIR  the CMake build tree (default DIR/build of --work); keep it to rebuild only what changed
#   --zig PATH   a full Zig executable (default: the release pinned in packaging/zig.pin, fetched into DIR/zig)
#   --jobs N     parallelism (default 4)
#   --out DIR    where ps3-game.exe is copied (default DIR/pack)
#
# Nothing derived from a game is committed or shipped: the executable holds the translated game and stays on the owner's machines.
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
gen=; work=/var/tmp/ps3rt-win; build=; zig=; jobs=4; out=
while [ $# -gt 0 ]; do
  case "$1" in
    --gen) gen="$2"; shift 2 ;;
    --work) work="$2"; shift 2 ;;
    --build) build="$2"; shift 2 ;;
    --zig) zig="$2"; shift 2 ;;
    --jobs) jobs="$2"; shift 2 ;;
    --out) out="$2"; shift 2 ;;
    -h|--help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown option $1" >&2; exit 2 ;;
  esac
done
[ -f "$gen/CMakeLists.txt" ] || { echo "--gen must be the ps3-gen output folder" >&2; exit 2; }
gen="$(cd "$gen" && pwd)"
mkdir -p "$work"; work="$(cd "$work" && pwd)"
out="${out:-$work/pack}"; build="${build:-$work/build}"
if [ -z "$zig" ]; then zig="$("$here/scripts/fetch-zig.sh" --host x86_64-linux --out "$work/zig" | tail -n 1)"; fi
[ -x "$zig" ] || { echo "no zig executable at $zig" >&2; exit 1; }
export PS3RT_ZIG="$zig" PS3RT_ZIG_TARGET=x86_64-windows-gnu
export ZIG_GLOBAL_CACHE_DIR="$work/zig-cache" ZIG_LOCAL_CACHE_DIR="$work/zig-cache"
cmake -S "$here/tools/game-project" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$here/cmake/zig-toolchain.cmake" -DPS3GEN_DIR="$gen" -DPS3RT_FETCH_SDL=ON
cmake --build "$build" -j "$jobs" --target ps3-game
mkdir -p "$out"
cp "$build/ps3-game.exe" "$out/"
file "$out/ps3-game.exe" | cut -c1-120
echo "[win] wrote $out/ps3-game.exe ($(du -h "$out/ps3-game.exe" | cut -f1))"
