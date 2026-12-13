#!/usr/bin/env bash
# The VS 2015+ runtime for NOT (ticket 0100), into OUTDIR (NOT's system32 takes its DLLs):
#  - api-ms-win-crt-*-l1-1-0.dll: the Universal CRT's API sets, forwarders to ReactOS's ucrtbase (ReactOS's ntdll
#    maps them only for programs in a Windows 10 compatibility mode)
#  - Wine's vcruntime140(_1) and msvcp140(_1, _2, _atomic_wait, _codecvt_ids), as they are, over ReactOS's ucrtbase
#    and Rainyday's kernel32 (tools/ros-build.sh: its Vista and Windows 7 exports, not/reactos/0008); msvcp140_atomic_wait's
#    kernelbase import renamed kernel32 (WaitOnAddress, the thread pool: Rainyday's kernel32 has them)
#   tools/not-winrt.sh OUTDIR
#   ROS_SYSTEM32=dir  ReactOS's system32 (ucrtbase)
#   WINE_PE=dir       Wine's 64-bit PE DLLs (default tools/wine-build.sh's: Wine at not/upstream.conf's WINE_TAG, built
#                     first if not yet; until 0145 the host's wine package's)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$1
s32=${ROS_SYSTEM32:?ROS_SYSTEM32: ReactOS system32}
wine=${WINE_PE:-/scratch/rainyday/us/wine/out}
[[ -n ${WINE_PE:-} || -f $wine/vcruntime140.dll ]] || "$here/wine-build.sh" "$wine" >&2 || exit 1
CC=${MINGW_CC:-x86_64-w64-mingw32-gcc}
pt="python3 -I $here/pe-tool.py"
b=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-winrt.XXXXXX")
trap 'rm -rf -- "$b"' EXIT
mkdir -p "$out"
ucrt=$s32/$(ls "$s32" | grep -ix ucrtbase.dll | head -1)
for f in vcruntime140.dll vcruntime140_1.dll msvcp140.dll msvcp140_1.dll msvcp140_2.dll msvcp140_atomic_wait.dll \
         msvcp140_codecvt_ids.dll; do
  [[ -f $wine/$f ]] || { echo "not-winrt: no $f in $wine" >&2; continue; }
  cp "$wine/$f" "$out/$f"
  if $pt imports "$out/$f" kernelbase.dll | grep -q .; then $pt rename-import "$out/$f" kernelbase.dll kernel32.dll; fi
done
# the UCRT's API sets: each forwards ucrtbase's whole export list
echo 'int __stdcall DllMain(void *h, unsigned r, void *p) { (void)h, (void)r, (void)p; return 1; }' > "$b/fw.c"
$CC -O2 -c -o "$b/fw.o" "$b/fw.c"
$pt exports "$ucrt" | awk '{print $1 "=ucrtbase." $1}' > "$b/ucrt.exp"
for s in conio convert environment filesystem heap locale math multibyte private process runtime stdio string time utility; do
  n=api-ms-win-crt-$s-l1-1-0
  { echo "LIBRARY $n.dll"; echo EXPORTS; cat "$b/ucrt.exp"; } > "$b/$n.def"
  $CC -shared -nostdlib -Wl,--entry,DllMain -o "$out/$n.dll" "$b/fw.o" "$b/$n.def"
done
echo "not-winrt: $out: $(ls "$out" | wc -l) DLLs"
