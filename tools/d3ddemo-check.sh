#!/usr/bin/env bash
# A small Direct3D 9 demo through NOT (ticket 0119): user/d3ddemo.c, a lit, textured cube turning in a game loop,
# with a depth buffer and a square the depth test must hide, through ReactOS's d3d9 (Wine's, wined3d) over Mesa's
# opengl32 (softpipe: tools/mesa-build.sh, built first if not yet), in rulswtest's APP mode, 2 GiB (as
# tools/ntd3d9-check.sh). Checks what the demo read back of its frames, and that its window was there.
#   tools/d3ddemo-check.sh KERNEL BUSYBOX [PICTURE.ppm]
#   MESA_OUT=dir: Mesa's DLLs (default tools/mesa-build.sh's); ROS_SYSTEM32 as rulswtest's (default the ISO's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
mesa=${MESA_OUT:-/scratch/rainyday/us/mesa/out}
[[ -f $mesa/opengl32.dll && -f $mesa/libgallium_wgl.dll ]] || "$here/mesa-build.sh" "$mesa" || exit 1
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-d3ddemo.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/d3ddemo.exe" "$here/../user/d3ddemo.c" -ld3d9 -lgdi32 -lm || exit 1
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=2G APPWINRT=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=150 APPSHOT="$w/shot" APPDLLS='d3d9.dll' APP='d3ddemo.exe 60' \
  APPFILES="d3ddemo.exe=$w/d3ddemo.exe opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll" \
  APPPRE='cp /tmp/d3ddemo.exe /tmp/opengl32.dll /tmp/libgallium_wgl.dll .' "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
for l in 'rulsw: app status 0' 'rulsw: app> d3ddemo: device 00000000' 'rulsw: app> d3ddemo: ok'; do
  grep -aqxF "$l" "$w/out" || { echo "d3ddemo-check: missing: $l"; ok=0; }
done
[[ -f "$w/shot/NOT d3d9 demo.ppm" ]] || { echo "d3ddemo-check: no window \"NOT d3d9 demo\" ($(cd "$w/shot" && ls))"; ok=0; }
grep -a 'd3ddemo:\|not implemented\|unhandled\|no exception dispatch' "$w/out"
[[ -n ${3:-} && -f "$w/shot/NOT d3d9 demo.ppm" ]] && cp "$w/shot/NOT d3d9 demo.ppm" "$3"
if ((ok)); then echo "d3ddemo-check: PASS"; else echo "d3ddemo-check: FAILED"; exit 1; fi
