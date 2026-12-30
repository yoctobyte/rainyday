#!/usr/bin/env bash
# NOT's own DLLs built i386, for 32-bit programs (WoW64, 0200), into OUTDIR (rulswtest puts them in syswow64):
#  - notext.dll: not/drv/notext.c's Win32 functions and kernel32 overrides (ovr_: HeapCreate, CreateWaitableTimerExW, ...; less the NT, Rtl and WoW64
#    ones: those are the 64-bit DLL's), what impfix.h points a 32-bit image's missing imports at
#  - notaud.drv and mmdevapi.dll: NOT's sound (winmm's driver, WASAPI's basics; their FIFO frames have no pointers)
#  - winrt/: the VS 2015+ runtime's API sets over the i386 ucrtbase (tools/not-winrt.sh WINRT_ARCH=i386)
# i686-w64-mingw32-gcc builds them (seven has none: built where it is, and given as WOW32=dir).
#   tools/wow32-build.sh OUTDIR
#   ROS_SYSWOW64=dir  ReactOS's i386 system32 (ucrtbase, kernel32: the runtime's)
#   WINE32=dir, MESA32=dir  Wine's and Mesa's i386 DLLs (Direct3D, below); MESA32G=dir: Mesa's i386 over not-gpu
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=$1
CC=${MINGW_CC32:-i686-w64-mingw32-gcc}
command -v "$CC" > /dev/null || { echo "wow32-build: no $CC" >&2; exit 1; }
b=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-wow32.XXXXXX")
trap 'rm -rf -- "$b"' EXIT
mkdir -p "$out"
dll() { "$CC" -O2 -w -shared -static-libgcc -Wl,--kill-at "$@"; }   # (stdcall: undecorated exports, as Windows')
# notext.dll without a C runtime: with mingw's msvcrt.dll imported, it and ReactOS's msvcrt.dll (whose HeapCreate
# notext overrides) imported each other, and every 32-bit program overflowed its stack at its start. Its few C
# functions from ntdll (an import library made here), a DllMain of its own (notext.c's is the 64-bit DLL's)
{ grep -vE '^\s*(Nt[A-Z]|Rtl[A-Z]|Wow64|ovr_wow64_|__wine)' "$here/../not/drv/notext.def"
  grep -E '^\s*(RtlFindExportedRoutineByName|RtlGetCurrentTransaction|RtlSetCurrentTransaction)\b' "$here/../not/drv/notext.def"; } > "$b/notext.def"   # (an export-table lookup in C,
  # either image's: ReactOS i386's ntdll has none, Wine's i386 dwrite imports it, d2d1 delay-loads dwrite; the current
  # transaction's pair: mingit32's and WinMerge's imports, i386's ntdll has neither)
printf 'LIBRARY ntdll.dll\nEXPORTS\nmemcpy\nmemmove\nmemset\nmemcmp\nstrcmp\nstrncmp\nstrlen\nwcslen\n' > "$b/ntcrt.def"
"${CC%gcc}dlltool" -d "$b/ntcrt.def" -l "$b/libntcrt.a"
printf '#include <windows.h>\nBOOL WINAPI notext_entry(HINSTANCE h, DWORD r, void *p) { (void)h, (void)r, (void)p; return TRUE; }\n' > "$b/entry.c"
"$CC" -O2 -w -shared -nostdlib -Wl,--kill-at -Wl,--entry,_notext_entry@12 -o "$out/notext.dll" "$here/../not/drv/notext.c" \
  "$b/entry.c" "$b/notext.def" "$b/libntcrt.a" -lntdll -lkernel32 -lgcc
printf 'LIBRARY notaud.drv\nEXPORTS\nDriverProc\nwodMessage\nmxdMessage\nwidMessage\nauxMessage\n' > "$b/notaud.def"
dll -o "$out/notaud.drv" "$here/../not/drv/notaud.c" "$b/notaud.def" -lwinmm
printf 'LIBRARY mmdevapi.dll\nEXPORTS\nDllGetClassObject PRIVATE\nDllCanUnloadNow PRIVATE\n' > "$b/mmdevapi.def"
dll -s -o "$out/mmdevapi.dll" "$here/../not/drv/notmmdev.c" "$b/mmdevapi.def" -lole32 -luuid
# x86/: the suite's own programs built i386 (rulswtest runs each as its 64-bit one is run, its lines checked the same)
mkdir -p "$out/x86"
while read -r n libs; do
  "$CC" -O2 -w -o "$out/x86/$n.exe" "$here/../user/$n.c" $libs
done <<'LIST'
ntmenutext
ntclip
ntdirwatch
ntjob
nttoolbar -lcomctl32
ntwin -luser32 -lgdi32
ntpaint -luser32 -lgdi32
ntpipe -ladvapi32
ntfonts -lgdi32
ntgl -lopengl32 -lgdi32
ntsock -lws2_32 -luser32
nttext -luser32 -lgdi32
ntpath -luser32 -lgdi32
ntcon
ntdwrite -ldwrite
LIST
# Direct3D for 32-bit programs: Wine's i386 DLLs (tools/wine-build.sh WINE_ARCH=i386: WINE32=dir) in syswow64 in
# ReactOS's ones' place, as the 64-bit side's (0145); Mesa's i386 GL (tools/mesa-build.sh MESA_ARCH=i386: MESA32=dir)
# in mesa/, per program as the 64-bit side's; d3d/: ntd3d9-check.sh's and d3d8-ddraw-check.sh's programs (WOW32=1)
if [[ -n ${WINE32:-} ]]; then
  for f in "$WINE32"/*.dll; do   # (not its VS runtime: winrt/'s, as the 64-bit side's)
    case ${f##*/} in vcruntime140*|msvcp140*) ;; *) cp "$f" "$out/" ;; esac
  done
fi
if [[ -n ${MESA32:-} ]]; then
  mkdir -p "$out/mesa" && cp "$MESA32/opengl32.dll" "$MESA32/libgallium_wgl.dll" "$out/mesa/"
fi
if [[ -n ${MESA32G:-} ]]; then          # (Mesa's i386 with virgl over not-gpu: mesa-build.sh NOTGPU=1 MESA_ARCH=i386)
  mkdir -p "$out/mesa-notgpu" && cp "$MESA32G/opengl32.dll" "$MESA32G/libgallium_wgl.dll" "$out/mesa-notgpu/"
fi
mkdir -p "$out/d3d" && "$CC" -O2 -w -o "$out/d3d/ntd3d9.exe" "$here/../user/ntd3d9.c" -lgdi32 -luuid
"$CC" -O2 -w -o "$out/d3d/ntd3d8.exe" "$here/../user/ntd3d8.c" -lgdi32 -luuid   # (d3d8-ddraw-check.sh's, WOW32=1)
"$CC" -O2 -w -o "$out/d3d/ntddraw.exe" "$here/../user/ntddraw.c" -lgdi32 -ldxguid
"$CC" -O2 -w -o "$out/d3d/d3d11tri.exe" "$here/../user/d3d11tri.c" -ld3d11 -ld3dcompiler_47 -ldxguid -lgdi32   # (d3d11-check.sh's)
"$CC" -O2 -w -o "$out/d3d/d2drect.exe" "$here/../user/d2drect.c" -ld2d1 -ld3d11 -ldxguid -lgdi32   # (its NOTGPU=1 one)
"$CC" -O2 -w -o "$out/ntdos.exe" "$here/../user/ntdos.c"   # (dos-check.sh's, WOW32=dir: 0218)
if [[ -n ${ROS_SYSWOW64:-} ]]; then
  WINRT_ARCH=i386 MINGW_CC=$CC ROS_SYSTEM32=$ROS_SYSWOW64 WINE32=${WINE32:-} "$here/not-winrt.sh" "$out/winrt" > /dev/null
else
  echo "wow32-build: no ROS_SYSWOW64: no winrt/" >&2
fi
echo "wow32-build: $out: $(find "$out" -type f | wc -l) files"
