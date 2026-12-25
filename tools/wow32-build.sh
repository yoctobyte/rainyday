#!/usr/bin/env bash
# NOT's own DLLs built i386, for 32-bit programs (WoW64, 0200), into OUTDIR (rulswtest puts them in syswow64):
#  - notext.dll: not/drv/notext.c's Win32 functions and overrides (ovr_: CreateWaitableTimerExW, ...; its def less the NT, Rtl and WoW64
#    ones: those are the 64-bit DLL's), what impfix.h points a 32-bit image's missing imports at
#  - notaud.drv and mmdevapi.dll: NOT's sound (winmm's driver, WASAPI's basics; their FIFO frames have no pointers)
#  - winrt/: the VS 2015+ runtime's API sets over the i386 ucrtbase (tools/not-winrt.sh WINRT_ARCH=i386)
# i686-w64-mingw32-gcc builds them (seven has none: built where it is, and given as WOW32=dir).
#   tools/wow32-build.sh OUTDIR
#   ROS_SYSWOW64=dir  ReactOS's i386 system32 (ucrtbase, kernel32: the runtime's)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$1
CC=${MINGW_CC32:-i686-w64-mingw32-gcc}
command -v "$CC" > /dev/null || { echo "wow32-build: no $CC" >&2; exit 1; }
b=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-wow32.XXXXXX")
trap 'rm -rf -- "$b"' EXIT
mkdir -p "$out"
# (not its HeapCreate override: with it every 32-bit program overflowed its stack at its start, to be found: 0200)
dll() { "$CC" -O2 -w -shared -static-libgcc -Wl,--kill-at "$@"; }   # (stdcall: undecorated exports, as Windows')
grep -vE '^\s*(Nt[A-Z]|Rtl[A-Z]|Wow64|ovr_wow64_|ovr_kernel32_HeapCreate|__wine)' "$here/../not/drv/notext.def" > "$b/notext.def"
dll -o "$out/notext.dll" "$here/../not/drv/notext.c" "$b/notext.def" -lntdll
printf 'LIBRARY notaud.drv\nEXPORTS\nDriverProc\nwodMessage\nmxdMessage\nwidMessage\nauxMessage\n' > "$b/notaud.def"
dll -o "$out/notaud.drv" "$here/../not/drv/notaud.c" "$b/notaud.def" -lwinmm
printf 'LIBRARY mmdevapi.dll\nEXPORTS\nDllGetClassObject PRIVATE\nDllCanUnloadNow PRIVATE\n' > "$b/mmdevapi.def"
dll -s -o "$out/mmdevapi.dll" "$here/../not/drv/notmmdev.c" "$b/mmdevapi.def" -lole32 -luuid
if [[ -n ${ROS_SYSWOW64:-} ]]; then
  WINRT_ARCH=i386 MINGW_CC=$CC ROS_SYSTEM32=$ROS_SYSWOW64 "$here/not-winrt.sh" "$out/winrt" > /dev/null
else
  echo "wow32-build: no ROS_SYSWOW64: no winrt/" >&2
fi
echo "wow32-build: $out: $(find "$out" -type f | wc -l) files"
