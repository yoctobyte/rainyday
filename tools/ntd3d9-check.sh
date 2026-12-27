#!/usr/bin/env bash
# Direct3D 9 through NOT (ticket 0104): user/ntd3d9.c draws a red triangle on blue through d3d9
# (Wine 11.0's, tools/wine-build.sh, on its wined3d; until 0145 ReactOS's, on d3dwine.dll) over Mesa's opengl32 (softpipe: tools/mesa-build.sh, built first if not
# yet), in rulswtest's APP mode. Checks each step, the window read back, and keeps the picture.
# The VM has 2 GiB: softpipe and wined3d together do not fit in the suite's 512 MiB. One VM (the lock taken here).
#   tools/ntd3d9-check.sh KERNEL BUSYBOX [PICTURE.ppm]
#   WOW32=dir (and ROS_SYSWOW64): the program 32-bit, WoW64's (tools/wow32-build.sh with WINE32 and MESA32: 0200)
#   MESA_OUT=dir: Mesa's DLLs (default tools/mesa-build.sh's); ROS_SYSTEM32 as rulswtest's (default the ISO's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-d3d9.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
if [[ -n ${WOW32:-} ]]; then            # (32-bit: WOW32's d3d/ntd3d9.exe and mesa/, Wine's i386 d3d9 in its syswow64;
  mesa=$WOW32/mesa                      #  ROS_SYSWOW64 as rulswtest's: 0200)
  [[ -f $mesa/opengl32.dll && -f $WOW32/d3d/ntd3d9.exe && -f $WOW32/d3d9.dll && -n ${ROS_SYSWOW64:-} ]] ||
    { echo "ntd3d9-check: WOW32 needs mesa/, d3d/ntd3d9.exe, d3d9.dll (tools/wow32-build.sh WINE32, MESA32) and ROS_SYSWOW64"; exit 1; }
  cp "$WOW32/d3d/ntd3d9.exe" "$w/"
  dlls='' a32='user32.dll gdi32.dll advapi32.dll ole32.dll version.dll setupapi.dll winmm.dll d3dx9_43.dll'   # (what Wine's i386 d3d9, wined3d
  extra="d3d9.dll=$WOW32/d3d9.dll wined3d.dll=$WOW32/wined3d.dll"   #  and Mesa import, from syswow64)
  pre="cp /tmp/ntd3d9.exe . && cp /tmp/opengl32.dll /tmp/libgallium_wgl.dll /tmp/d3d9.dll /tmp/wined3d.dll ../syswow64/"   # (the
  # program runs in system32, which a 32-bit one sees as syswow64 (Wine's redirection): its DLLs there, Mesa's GL in
  # ReactOS i386's GL 1.1's place)
else
  mesa=${MESA_OUT:-/scratch/rainyday/us/mesa/out}
  [[ -f $mesa/opengl32.dll && -f $mesa/libgallium_wgl.dll ]] || "$here/mesa-build.sh" "$mesa" || exit 1
  ${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/ntd3d9.exe" "$here/../user/ntd3d9.c" -lgdi32 -luuid || exit 1
  dlls='d3d9.dll d3dx9_43.dll' a32='' extra='' pre='cp /tmp/ntd3d9.exe /tmp/opengl32.dll /tmp/libgallium_wgl.dll .'
fi
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=2G APPWINRT=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=150 APPSHOT="$w/shot" APPDLLS="$dlls" APP32DLLS="$a32" APP='ntd3d9.exe 5' \
  APPFILES="ntd3d9.exe=$w/ntd3d9.exe opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll $extra" \
  APPPRE="$pre" "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
for l in 'rulsw: app status 0' 'rulsw: app> ntd3d9: Direct3DCreate9 made' 'rulsw: app> ntd3d9: CreateDevice 00000000' \
         'rulsw: app> ntd3d9: DrawPrimitiveUP 00000000' 'rulsw: app> ntd3d9: Present 00000000' \
         'rulsw: app> ntd3d9: window at the middle 0000ff, at a corner ff0000' \
         'rulsw: app> ntd3d9: D3DXMatrixMultiply right' 'rulsw: app> ntd3d9: D3DXCreateTexture 00000000 16x16' \
         'rulsw: app> ntd3d9: D3DXCreateFont 00000000' 'rulsw: app> ntd3d9: d3dx9 text there' 'rulsw: app> ntd3d9: done'; do   # (d3dx9:
         # ReactOS's d3dx9_43, by name: the i386 one since ReactOS 0075)
  grep -aqxF "$l" "$w/out" || { echo "ntd3d9-check: missing: $l"; ok=0; }
done
grep -a 'ntd3d9:\|not implemented\|unhandled\|no exception dispatch' "$w/out"
[[ -n ${3:-} && -f $w/shot/ntd3d9.ppm ]] && cp "$w/shot/ntd3d9.ppm" "$3"
[[ -n ${NTD3D9_LOG:-} ]] && cp "$w/out" "$NTD3D9_LOG"   # (the whole run: NOT's log too)
if ((ok)); then echo "ntd3d9-check: PASS"; else echo "ntd3d9-check: FAILED"; exit 1; fi
