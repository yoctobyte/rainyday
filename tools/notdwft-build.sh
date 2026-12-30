#!/usr/bin/env bash
# notdwft.dll (not/drv/notdwft/notdwft.c, 0236): Wine 11's dwrite Unix side (dlls/dwrite/freetype.c, unchanged) as
# a PE DLL, with ReactOS's FreeType linked in. notext.dll hands dwrite's Unix calls to it.
#   tools/notdwft-build.sh [OUT]   (OUT default: Wine's out, /scratch/rainyday/us/wine/out; WINE_ARCH=i386: 32-bit,
#                                   into out-i386)
# Needs tools/wine-build.sh's source and build directories (its generated headers) and ReactOS's source
# (ROS_SRC, default /scratch/rainyday/ros-2f40c31: the pinned commit's sdk/lib/3rdparty/freetype).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=${WINE_WORK:-/scratch/rainyday/us/wine}
tag=$(sed -n 's/^WINE_TAG=\([^ #]*\).*/\1/p' "$here/../not/upstream.conf")
arch=${WINE_ARCH:-x86_64}
case $arch in
  x86_64) cc=x86_64-w64-mingw32-gcc ar=x86_64-w64-mingw32-ar sfx= ;;
  i386) cc=i686-w64-mingw32-gcc ar=i686-w64-mingw32-ar sfx=-i386 ;;
  *) echo "notdwft-build: WINE_ARCH is x86_64 or i386" >&2; exit 1 ;;
esac
src=$work/$tag bld=$work/build-$tag$sfx ft=${ROS_SRC:-/scratch/rainyday/ros-2f40c31}/sdk/lib/3rdparty/freetype
out=${1:-$work/out$sfx}
d=$here/../not/drv/notdwft
for x in "$src/dlls/dwrite/freetype.c" "$bld/include/dwrite.h" "$ft/CMakeLists.txt"; do
  [[ -f $x ]] || { echo "notdwft-build: no $x (tools/wine-build.sh; ROS_SRC)" >&2; exit 1; }
done
tmp=$(mktemp -d); trap 'rm -rf "${tmp:?}"' EXIT
for s in $(sed -n '/set(SOURCES/,/^)/p' "$ft/CMakeLists.txt" | grep -o 'src/[^ ]*\.c\|builds/[^ ]*\.c'); do
  $cc -O2 -c -DFT2_BUILD_LIBRARY -fno-builtin-malloc -Wno-array-parameter -I"$ft/include" -o "$tmp/$(echo "$s" | tr / _).o" "$ft/$s"
done
$ar rcs "$tmp/libft.a" "$tmp"/*.o
# (freetype.c with Wine's own headers, as Wine builds PE code; config.h and dlfcn.h ours)
$cc -O2 -c -nostdinc -isystem "$($cc -print-file-name=include)" -I"$d" -I"$bld/include" -I"$src/include/msvcrt" \
    -I"$src/include" -I"$src/dlls/dwrite" -I"$ft/include" -D__WINESRC__ -fno-builtin -o "$tmp/freetype_w.o" "$src/dlls/dwrite/freetype.c"
$cc -O2 -Wall -c -I"$ft/include" -o "$tmp/notdwft.o" "$d/notdwft.c"
mkdir -p "$out"
$cc -shared -s -o "$out/notdwft.dll" "$tmp/notdwft.o" "$tmp/freetype_w.o" "$tmp/libft.a"
echo "notdwft-build: $out/notdwft.dll"
