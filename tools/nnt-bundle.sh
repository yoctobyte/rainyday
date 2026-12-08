#!/usr/bin/env bash
# NNT into a root directory (ticket 0084): /bin/nnt, its helpers
# (/usr/lib/nnt: peload, nnt-x11, nnt-ppm), and ReactOS's programs PROG...
# with every DLL they import (delay-loaded ones and export forwarders'
# DLLs too, lpk.dll, the side-by-side assemblies: comctl32 v6 and theirs),
# ReactOS's fonts and NNT's own (OpenDyslexic), the registry.
#   tools/nnt-bundle.sh ROOT PROG.EXE...
#   ROS_SYSTEM32=dir  ReactOS's system32 (its ../winsxs, ../Fonts beside it)
#   NNTCC="gcc ..."   how NNT is built (default static gcc); X11=0: no nnt-x11
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$1; shift
s32=${ROS_SYSTEM32:?ROS_SYSTEM32: ReactOS system32}
CC=${NNTCC:-gcc -O2 -Wall -static}
b=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-nntb.XXXXXX")
trap 'rm -rf -- "$b"' EXIT
$CC -I"$here/../include/uapi" -o "$b/nnt" "$here"/../nnt/nnt.c "$here"/../nnt/nt_*.c -lm
$CC -I"$here/../include/uapi" -o "$b/peload" "$here/../nnt/peload.c"
$CC -I"$here/../include/uapi" -I"$here/../nnt" -o "$b/nnt-ppm" "$here/../nnt/nnt-ppm.c"
[[ ${X11:-1} == 0 ]] || $CC -I"$here/../nnt" -o "$b/nnt-x11" "$here/../nnt/nnt-x11.c" -lxcb-shm -lxcb -lXau -lXdmcp
install -D -m 755 "$b/nnt" "$root/bin/nnt"
for f in peload nnt-ppm nnt-x11; do [[ -f $b/$f ]] && install -D -m 755 "$b/$f" "$root/usr/lib/nnt/$f"; done
d=$root/usr/lib/nnt/c/ReactOS
mkdir -p "$d/system32" "$d/Fonts" "$d/winsxs/manifests" "$root/var/lib/nnt"
peimports() {                           # (imports, delay-loaded ones, export forwarders' DLLs)
  x86_64-w64-mingw32-objdump -p "$1" | sed -n 's/.*DLL Name: //p; s/.*Forwarder RVA -- \([^.]*\)\..*/\1.dll/p'
  "$here/pe-delay-imports.py" "$1"
}
todo=("$@" lpk.dll ntdll.dll kernel32.dll c_1252.nls c_437.nls l_intl.nls c_20127.nls)
for f in "$s32"/../winsxs/*_*/*.dll; do
  [[ -f $f ]] && for i in $(peimports "$f" | sort -u); do todo+=("$i"); done
done
seen=" "
while ((${#todo[@]})); do
  f=${todo[0]}; todo=("${todo[@]:1}")
  lf=$(ls "$s32" | grep -ix -- "$f" | head -1) || true
  [[ -z $lf || $seen == *" $lf "* ]] && continue
  seen+="$lf "
  cp "$s32/$lf" "$d/system32/"
  case $lf in *.nls) continue;; esac
  for i in $(peimports "$s32/$lf" | sort -u); do todo+=("$i"); done
done
chmod 755 "$d"/system32/*.exe "$d"/system32/*.EXE 2>/dev/null || true    # (run as programs: binfmt_misc)
for a in "$s32"/../winsxs/*_*; do [[ -d $a ]] && cp -r "$a" "$d/winsxs/"; done
cp "$s32"/../winsxs/manifests/*.manifest "$d/winsxs/manifests/" 2>/dev/null || true
cp "$s32"/../Fonts/*.ttf "$d/Fonts/" 2>/dev/null || true
cp "${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}"/fonts/OpenDyslexic-*.otf "$d/Fonts/" 2>/dev/null || true
cp "$here/../nnt/registry/machine.reg" "$here/../nnt/registry/user.reg" "$root/var/lib/nnt/"
echo "nnt-bundle: $root: $(wc -w <<< "$seen") files from system32, $(du -sh "$d" | cut -f1)"
