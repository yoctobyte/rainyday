#!/usr/bin/env bash
# NOT's Windows side built on the machine that runs it (Nodisx's "PE/NOT support: yes", ticket 0171; the owner
# 2026-12-22: built on site, no prebuilt PE DLLs). Two steps:
#   tools/not-onsite.sh fetch SRCDIR        online, once: ReactOS's source at not/upstream.conf's ROS_ONE_COMMIT
#                                           (ROS_ONE_SRC_URL), its SHA-256 checked (ROS_ONE_SRC_SHA256)
#   tools/not-onsite.sh build SRCDIR OUT    offline: ReactOS's userland from that archive with all of Rainyday's
#                                           patches (tools/ros-system32.sh, ROS_SRC), and notext.dll
# OUT then holds reactos/ (system32, Fonts, winsxs, Globalization...; as ROS_SYSTEM32=OUT/reactos/system32 with
# ROS_PATCHED= for not-bundle, mklive and the tests: every DLL in it is patched already) and notext.dll.
# Needs, all on site: bash, git (its apply only), tar, gzip, cmake, ninja, bison, flex, a host C compiler (gcc:
# ReactOS's host tools), clang 21 (clang-cl, lld-link, llvm-lib, llvm-rc, llvm-mt), mingw-w64's binutils
# (x86_64-w64-mingw32-as, -windmc, -objdump) and its gcc with its crt (as ReactOS's assembler and for notext).
# Python is not needed. ROS_JOBS=threads (default 2); ROS_WORK=the build tree's place (default SRCDIR).
# Time: about an hour at 8 threads on a recent desktop (seven: 17 min for the build at 8 threads, 2026-12-22, with
# its tree made once before), several at 2. Disk: about 2 GB for the tree and its output.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
source "$here/../not/upstream.conf"
cmd=${1:-} src=${2:-}
[[ ($cmd == fetch && -n $src) || ($cmd == build && -n $src && -n ${3:-}) ]] ||
  { echo "usage: not-onsite.sh fetch SRCDIR | build SRCDIR OUT" >&2; exit 2; }
arc=$src/reactos-$ROS_ONE_COMMIT.tar.gz
if [[ $cmd == fetch ]]; then
  mkdir -p "$src"
  [[ -f $arc ]] || curl -fL --retry 3 -o "$arc.part" "$ROS_ONE_SRC_URL" && { [[ -f $arc ]] || mv "$arc.part" "$arc"; }
  h=$(sha256sum "$arc" | cut -d' ' -f1)
  [[ $h == "$ROS_ONE_SRC_SHA256" ]] || { echo "not-onsite: $arc: SHA-256 $h, not $ROS_ONE_SRC_SHA256" >&2; exit 1; }
  echo "not-onsite: $arc checked"
  exit 0
fi
out=$3
mkdir -p "$out"
ROS_SRC=$arc ROS_WORK=${ROS_WORK:-$src} "$here/ros-system32.sh" "$ROS_ONE_COMMIT" "$out/reactos"
x86_64-w64-mingw32-gcc -O2 -Wall -shared -o "$out/notext.dll" "$here/../not/drv/notext.c" "$here/../not/drv/notext.def" \
  -lws2_32 -lntdll
echo "not-onsite: $out: reactos/ ($(find "$out/reactos" -type f | wc -l) files), notext.dll"
