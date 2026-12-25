#!/usr/bin/env bash
# Direct3D 11 through NOT (ticket 0145): user/d3d11tri.c, a red triangle over a blue clear through Wine's d3d11,
# dxgi, d3dcompiler_47 and wined3d (beside the program, as a program's own DLLs) over Mesa's opengl32 (softpipe:
# tools/mesa-build.sh), in rulswtest's APP mode, 2 GiB (as tools/d3ddemo-check.sh). Checks the device, the
# feature level and the picture read back from the back buffer, and that its window was there.
# softpipe stops wined3d at feature level 9_3 (no polygon offset clamp), where Wine's d3d11 takes a shader's
# Direct3D 9 part, which Wine's d3dcompiler_47 does not write: so by default the device is checked and the
# triangle is not. NOTGPU=1: through not-gpu instead (as tools/notgpu-e2e-check.sh: Mesa's virgl, the test-only
# Alpine overlay's llvmpipe, 3 GiB), whose GL takes wined3d to 11_0, and the triangle is checked; and Direct2D
# (user/d2drect.c: Wine's d2d1 on the swap chain's surface, a red rectangle over blue, read back) before it.
#   tools/d3d11-check.sh KERNEL BUSYBOX
#   WOW32=dir (and ROS_SYSWOW64): the program 32-bit, WoW64's (tools/wow32-build.sh with WINE32 and MESA32: 0200)
#   WINE_PE=dir: Wine's x86_64 PE DLLs (default tools/wine-build.sh's: Wine at not/upstream.conf's WINE_TAG)
#   D3D11_TRACE=1: NOT's calls logged from d2drect's start on (APPLOG=file keeps them)
#   WINEDEBUG=channels: Wine's debug output in the program (+d3d_caps, say)
#   MESA_OUT=dir: Mesa's DLLs (default tools/mesa-build.sh's); ROS_SYSTEM32 as rulswtest's (default the ISO's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
wine=${WINE_PE:-/scratch/rainyday/us/wine/out}
[[ -n ${WINE_PE:-} || -n ${WOW32:-} || -f $wine/wined3d.dll ]] || "$here/wine-build.sh" "$wine" || exit 1
gpu=${NOTGPU:-0}
if ((gpu)); then
  mesa=${MESA_OUT:-/scratch/rainyday/us/mesa/out-notgpu}
  ov=${NOTGPU_OVERLAY:-/scratch/rainyday/us/notgpu-overlay}
  [[ -n ${WOW32:-} || -f $mesa/opengl32.dll ]] || NOTGPU=1 "$here/mesa-build.sh" "$mesa" || exit 1
  [[ -f $ov/alp.tar ]] || "$here/notgpu-overlay.sh" "$ov" || exit 1
else
  mesa=${MESA_OUT:-/scratch/rainyday/us/mesa/out}
  [[ -n ${WOW32:-} || ( -f $mesa/opengl32.dll && -f $mesa/libgallium_wgl.dll ) ]] || "$here/mesa-build.sh" "$mesa" || exit 1
fi
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-d3d11.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
a32= dl64="advapi32.dll gdi32.dll user32.dll"
if [[ -n ${WOW32:-} ]]; then            # (32-bit, 0200: WOW32's d3d/d3d11tri.exe; Wine's i386 d3d11, dxgi, d3dcompiler_47,
  mesa=$WOW32/mesa                      #  wined3d in its syswow64; Mesa's GL put there: a 32-bit program sees system32 as it)
  ((gpu)) && mesa=$WOW32/mesa-notgpu    # (NOTGPU: Mesa's i386 virgl, MESA32G; d2drect.exe 32-bit too)
  [[ -f $mesa/opengl32.dll && -f $WOW32/d3d/d3d11tri.exe && -f $WOW32/d3d11.dll && -n ${ROS_SYSWOW64:-} ]] ||
    { echo "d3d11-check: WOW32 needs $mesa, d3d/d3d11tri.exe, d3d11.dll (tools/wow32-build.sh WINE32, MESA32, MESA32G) and ROS_SYSWOW64"; exit 1; }
  cp "$WOW32/d3d/d3d11tri.exe" "$w/"
  ((gpu)) && cp "$WOW32/d3d/d2drect.exe" "$w/"
  files="d3d11tri.exe=$w/d3d11tri.exe opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll"
  pre="cp /tmp/d3d11tri.exe . && cp /tmp/opengl32.dll /tmp/libgallium_wgl.dll ../syswow64/"
  a32='advapi32.dll gdi32.dll user32.dll ole32.dll version.dll setupapi.dll winmm.dll' dl64=
else
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/d3d11tri.exe" "$here/../user/d3d11tri.c" -ld3d11 -ld3dcompiler_47 -ldxguid -lgdi32 || exit 1
wdlls="d3d11.dll dxgi.dll wined3d.dll d3dcompiler_47.dll"
((${NOTGPU:-0})) && wdlls+=" d2d1.dll d3d10_1.dll d3d10core.dll dwrite.dll"   # (d2d1's)
files="d3d11tri.exe=$w/d3d11tri.exe opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll"
for d in $wdlls; do [[ -f $wine/$d ]] || { echo "d3d11-check: no $wine/$d"; exit 1; }; files+=" $d=$wine/$d"; done
pre="cp /tmp/d3d11tri.exe /tmp/opengl32.dll /tmp/libgallium_wgl.dll $(for d in $wdlls; do printf '/tmp/%s ' $d; done)."
fi
mem=2G extra=0
if ((gpu)); then   # (not-gpu from the overlay, as notgpu-e2e-check.sh)
  [[ -n ${WOW32:-} ]] || ${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/d2drect.exe" "$here/../user/d2drect.c" -ld2d1 -ld3d11 -ldxguid -lgdi32 || exit 1
  files+=" alp.tar=$ov/alp.tar not-gpu.sh=$ov/not-gpu.sh d2drect.exe=$w/d2drect.exe"
  pre='mkdir -p /opt/alp && tar -xf /tmp/alp.tar -C /opt/alp && rm /tmp/alp.tar; cp /tmp/not-gpu.sh /usr/lib/not/not-gpu; chmod 755 /usr/lib/not/not-gpu
'"$pre"'
cp /tmp/d2drect.exe .; '"${D3D11_TRACE:+kill -USR1 \$(pidof not); }"'timeout -s KILL 120 ./d2drect.exe > /tmp/bg-d2d.out 2>&1; echo "d2drect status $?" >> /tmp/bg-d2d.out' 
  mem=3G extra=300
fi
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=$mem APPEXTRA=$extra APPWINRT=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=150 APPSHOT="$w/shot" APPDLLS="$dl64" APP32DLLS="$a32" APP="d3d11tri.exe 30${WINEDEBUG:+ $WINEDEBUG}" APPFILES="$files" \
  APPPRE="$pre" \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
need=('rulsw: app> d3d11tri: device 00000000')
((gpu)) && need+=('rulsw: app status 0' 'rulsw: app> d3d11tri: feature level b000' 'rulsw: app> d3d11tri: ok'
                  'rulsw: bg-d2d.out> d2drect: ok' 'rulsw: bg-d2d.out> d2drect status 0')
for l in "${need[@]}"; do
  grep -aqxF "$l" "$w/out" || { echo "d3d11-check: missing: $l"; ok=0; }
done
[[ -f "$w/shot/NOT d3d11 triangle.ppm" ]] || { echo "d3d11-check: no window \"NOT d3d11 triangle\" ($(cd "$w/shot" && ls))"; ok=0; }
grep -a 'd3d11tri:\|d2drect\|virgl\|not implemented\|unhandled\|no exception dispatch\|imports from the _vista' "$w/out"
[[ -n ${D3D11_LOG:-} ]] && cp "$w/out" "$D3D11_LOG"
if ((ok)); then echo "d3d11-check: PASS"; else echo "d3d11-check: FAILED"; exit 1; fi
