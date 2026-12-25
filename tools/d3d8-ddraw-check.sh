#!/usr/bin/env bash
# Direct3D 8 and DirectDraw through NOT (0145: Wine 11.0's d3d8 and ddraw, tools/wine-build.sh, on its wined3d) over
# Mesa's opengl32 (softpipe: tools/mesa-build.sh, built first if not yet), in rulswtest's APP mode: user/ntddraw.c
# first (APPPRE: colour-fill blits, a Lock read back, a blit to the window through a clipper), then user/ntd3d8.c
# (ntd3d9.c's red triangle on blue, through d3d8). Checks each step and both windows read back; keeps the pictures.
# 2 GiB, as ntd3d9-check.sh. One VM (the lock taken here).
#   tools/d3d8-ddraw-check.sh KERNEL BUSYBOX [PICTURE-DIR]
#   D3D8_LOG=FILE: the whole run's output kept there
#   WOW32=dir (and ROS_SYSWOW64): the programs 32-bit, WoW64's (tools/wow32-build.sh with WINE32 and MESA32: 0200)
#   MESA_OUT=dir: Mesa's DLLs (default tools/mesa-build.sh's); ROS_SYSTEM32 as rulswtest's (default the ISO's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-d3d8.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
if [[ -n ${WOW32:-} ]]; then            # (32-bit, 0200: WOW32's d3d/ programs and mesa/; Wine's i386 d3d8, ddraw, wined3d
  mesa=$WOW32/mesa                      #  in its syswow64; Mesa's GL put there too: a 32-bit program sees system32 as it)
  [[ -f $mesa/opengl32.dll && -f $WOW32/d3d/ntd3d8.exe && -f $WOW32/d3d/ntddraw.exe && -f $WOW32/d3d8.dll && -n ${ROS_SYSWOW64:-} ]] ||
    { echo "d3d8-ddraw-check: WOW32 needs mesa/, d3d/ntd3d8.exe, ntddraw.exe, d3d8.dll (tools/wow32-build.sh WINE32, MESA32) and ROS_SYSWOW64"; exit 1; }
  cp "$WOW32/d3d/ntd3d8.exe" "$WOW32/d3d/ntddraw.exe" "$w/"
  dlls='' a32='user32.dll gdi32.dll advapi32.dll ole32.dll version.dll setupapi.dll winmm.dll' gl=../syswow64/
else
  mesa=${MESA_OUT:-/scratch/rainyday/us/mesa/out}
  [[ -f $mesa/opengl32.dll && -f $mesa/libgallium_wgl.dll ]] || "$here/mesa-build.sh" "$mesa" || exit 1
  cc=${PECC:-x86_64-w64-mingw32-gcc}
  $cc -O2 -Wall -o "$w/ntd3d8.exe" "$here/../user/ntd3d8.c" -lgdi32 -luuid || exit 1
  $cc -O2 -Wall -o "$w/ntddraw.exe" "$here/../user/ntddraw.c" -lgdi32 -ldxguid || exit 1
  dlls='d3d8.dll ddraw.dll' a32='' gl=.
fi
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=2G APPEXTRA=200 APPWINRT=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=150 APPSHOT="$w/shot" APPDLLS="$dlls" APP32DLLS="$a32" APP='ntd3d8.exe 5' \
  APPFILES="ntd3d8.exe=$w/ntd3d8.exe ntddraw.exe=$w/ntddraw.exe opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll" \
  APPPRE="cp /tmp/ntd3d8.exe /tmp/ntddraw.exe . && cp /tmp/opengl32.dll /tmp/libgallium_wgl.dll $gl; timeout -s KILL 60 ./ntddraw.exe > /tmp/bg-ddraw.out 2>&1; echo \"ntddraw status \$?\" >> /tmp/bg-ddraw.out" \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
for l in 'rulsw: app status 0' 'rulsw: app> ntd3d8: Direct3DCreate8 made' 'rulsw: app> ntd3d8: CreateDevice 00000000' \
         'rulsw: app> ntd3d8: DrawPrimitiveUP 00000000' 'rulsw: app> ntd3d8: Present 00000000' \
         'rulsw: app> ntd3d8: window at the middle 0000ff, at a corner ff0000' 'rulsw: app> ntd3d8: done' \
         'rulsw: bg-ddraw.out> ntddraw: DirectDrawCreateEx 00000000' 'rulsw: bg-ddraw.out> ntddraw: primary 00000000' \
         'rulsw: bg-ddraw.out> ntddraw: fill red 00000000' 'rulsw: bg-ddraw.out> ntddraw: Lock 00000000' \
         'rulsw: bg-ddraw.out> ntddraw: surface at the middle ff0000, at a corner 0000ff' \
         'rulsw: bg-ddraw.out> ntddraw: to the window 00000000' \
         'rulsw: bg-ddraw.out> ntddraw: window at the middle 0000ff, at a corner ff0000' \
         'rulsw: bg-ddraw.out> ntddraw: done' 'rulsw: bg-ddraw.out> ntddraw status 0'; do
  grep -aqxF "$l" "$w/out" || { echo "d3d8-ddraw-check: missing: $l"; ok=0; }
done
grep -a 'ntd3d8:\|ntddraw\|not implemented\|unhandled\|no exception dispatch' "$w/out"
[[ -n ${D3D8_LOG:-} ]] && cp "$w/out" "$D3D8_LOG"
[[ -n ${3:-} ]] && mkdir -p "$3" && cp "$w"/shot/*.ppm "$3"/ 2>/dev/null
if ((ok)); then echo "d3d8-ddraw-check: PASS"; else echo "d3d8-ddraw-check: FAILED"; exit 1; fi
