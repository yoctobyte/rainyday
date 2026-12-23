#!/usr/bin/env bash
# Direct3D 9 through NOT (ticket 0104): user/ntd3d9.c draws a red triangle on blue through d3d9
# (Wine 11.0's, tools/wine-build.sh, on its wined3d; until 0145 ReactOS's, on d3dwine.dll) over Mesa's opengl32 (softpipe: tools/mesa-build.sh, built first if not
# yet), in rulswtest's APP mode. Checks each step, the window read back, and keeps the picture.
# The VM has 2 GiB: softpipe and wined3d together do not fit in the suite's 512 MiB. One VM (the lock taken here).
#   tools/ntd3d9-check.sh KERNEL BUSYBOX [PICTURE.ppm]
#   MESA_OUT=dir: Mesa's DLLs (default tools/mesa-build.sh's); ROS_SYSTEM32 as rulswtest's (default the ISO's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
mesa=${MESA_OUT:-/scratch/rainyday/us/mesa/out}
[[ -f $mesa/opengl32.dll && -f $mesa/libgallium_wgl.dll ]] || "$here/mesa-build.sh" "$mesa" || exit 1
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-d3d9.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/ntd3d9.exe" "$here/../user/ntd3d9.c" -lgdi32 -luuid || exit 1
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=2G APPWINRT=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=150 APPSHOT="$w/shot" APPDLLS='d3d9.dll' APP='ntd3d9.exe 5' \
  APPFILES="ntd3d9.exe=$w/ntd3d9.exe opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll" \
  APPPRE='cp /tmp/ntd3d9.exe /tmp/opengl32.dll /tmp/libgallium_wgl.dll .' "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
for l in 'rulsw: app status 0' 'rulsw: app> ntd3d9: Direct3DCreate9 made' 'rulsw: app> ntd3d9: CreateDevice 00000000' \
         'rulsw: app> ntd3d9: DrawPrimitiveUP 00000000' 'rulsw: app> ntd3d9: Present 00000000' \
         'rulsw: app> ntd3d9: window at the middle 0000ff, at a corner ff0000' 'rulsw: app> ntd3d9: done'; do
  grep -aqxF "$l" "$w/out" || { echo "ntd3d9-check: missing: $l"; ok=0; }
done
grep -a 'ntd3d9:\|not implemented\|unhandled\|no exception dispatch' "$w/out"
[[ -n ${3:-} && -f $w/shot/ntd3d9.ppm ]] && cp "$w/shot/ntd3d9.ppm" "$3"
if ((ok)); then echo "ntd3d9-check: PASS"; else echo "ntd3d9-check: FAILED"; exit 1; fi
