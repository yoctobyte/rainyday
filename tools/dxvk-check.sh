#!/usr/bin/env bash
# Direct3D 11 through DXVK on venus, in rulswtest's VM (ticket 0169): user/d3d11tri.c (a red triangle over a blue
# clear, read back from the back buffer) with DXVK's d3d11 and dxgi beside it (not/upstream.conf's DXVK_VERSION, its
# release's x64 DLLs) and Wine's d3dcompiler_47 (its shaders; it imports wined3d, which carries vkd3d-shader), DXVK on the Khronos loader (vulkan-1.dll) and Mesa's
# venus (vulkan_virtio.dll, the registry's driver) over NOT's \\.\NotGpu to not-gpu on the host's Vulkan: in the VM
# lavapipe, from the test-only overlay (tools/notgpu-overlay.sh NOTGPU_VK=1), as tools/notgpu-vk-check.sh.
# Checks the device, feature level 11_0, the picture and the window. VM: 3 GiB.
#   tools/dxvk-check.sh KERNEL BUSYBOX     (DXVK_HUD etc. not passed; DXVK's log is on the program's stderr)
#   WINE_PE=dir: Wine's x86_64 PE DLLs (d3dcompiler_47; default tools/wine-build.sh's)  DXVK_DIR=its release, unpacked
#   DXVK_FRAMES=n: frames d3d11tri draws (30)
#   DXVK_DUMP=secs: NOT's unanswered calls dumped that long after the start (a hang: where)
#   DXVK_ENV=VAR=VALUE@...: set for d3d11tri (DXVK_LOG_LEVEL=debug@VK_LOADER_DEBUG=all@VN_DEBUG=init,vtest), no spaces
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
pin() { sed -n "s/^$1=\([^ #]*\).*/\1/p" "$here/../not/upstream.conf"; }
ver=$(pin DXVK_VERSION) sha=$(pin DXVK_SHA256)
wine=${WINE_PE:-/scratch/rainyday/us/wine/out}
[[ -n ${WINE_PE:-} || -f $wine/d3dcompiler_47.dll ]] || "$here/wine-build.sh" "$wine" || exit 1
mesa=${MESA_OUT:-${MESA_DIR:-/scratch/rainyday/us/mesa}/out-venus}   # (MESA_DIR: seven-run.sh's)
vkl=${VULKAN_OUT:-/scratch/rainyday/us/vulkan/out}
ov=${NOTGPU_VK_OVERLAY:-/scratch/rainyday/us/notgpu-overlay-vk}
[[ -f $mesa/vulkan_virtio.dll ]] || VENUS=1 "$here/mesa-build.sh" "$mesa" || exit 1
[[ -f $vkl/vulkan-1.dll ]] || "$here/vulkan-loader-build.sh" "$vkl" || exit 1
[[ -f $ov/alp.tar ]] || NOTGPU_VK=1 "$here/notgpu-overlay.sh" "$ov" || exit 1
dx=${DXVK_DIR:-}
if [[ -z $dx ]]; then                   # (the pinned release, fetched once, its SHA-256 checked)
  dw=${DXVK_WORK:-${APPS_CACHE:-/scratch/rainyday/us}/dxvk}
  mkdir -p "$dw" && tar=$dw/dxvk-$ver.tar.gz
  [[ -f $tar ]] || curl -sSfL -o "$tar" "https://github.com/doitsujin/dxvk/releases/download/v$ver/dxvk-$ver.tar.gz" || exit 1
  echo "$sha  $tar" | sha256sum -c --quiet || { echo "dxvk-check: $tar is not the release pinned here"; exit 1; }
  [[ -d $dw/dxvk-$ver ]] || tar -C "$dw" -xzf "$tar" || exit 1
  dx=$dw/dxvk-$ver
fi
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-dxvk.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/d3d11tri.exe" "$here/../user/d3d11tri.c" -ld3d11 -ld3dcompiler_47 -ldxguid -lgdi32 || exit 1
s32=/usr/lib/not/c/ReactOS/system32
pre='mkdir -p /opt/alp && tar -xf /tmp/alp.tar -C /opt/alp && rm /tmp/alp.tar; cp /tmp/not-gpu.sh /usr/lib/not/not-gpu; chmod 755 /usr/lib/not/not-gpu
cp /tmp/vulkan_virtio.dll /tmp/virtio_icd.json '"$s32"'/; cp /tmp/vulkan-1.dll .; mkdir -p /usr/lib/not/c/dxvk; cp /tmp/d3d11tri.exe /tmp/d3d11.dll /tmp/dxgi.dll /tmp/d3dcompiler_47.dll /tmp/wined3d.dll /usr/lib/not/c/dxvk/'
# (the program and DXVK in a folder of their own, C:\\dxvk, as on Windows: in system32 the loader's DXGI adapter search
#  loads system32's dxgi.dll, DXVK's, which calls the loader back and spins on its lock)
[[ -n ${DXVK_DUMP:-} ]] && pre+="; (sleep $DXVK_DUMP; kill -USR2 \$(pidof not)) &"   # (DXVK_DUMP=secs: NOT's unanswered calls then, in its log)
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=3G APPEXTRA=300 APPWINRT=1 APPSECS=${DXVK_SECS:-150} APPSHOT="$w/shot" APPLOG="$w/log" \
  APPDLLS='advapi32.dll gdi32.dll user32.dll cfgmgr32.dll opengl32.dll' APP="../../dxvk/d3d11tri.exe ${DXVK_FRAMES:-30}${DXVK_ENV:+ $DXVK_ENV}" \
  APPFILES="alp.tar=$ov/alp.tar not-gpu.sh=$ov/not-gpu.sh d3d11tri.exe=$w/d3d11tri.exe d3d11.dll=$dx/x64/d3d11.dll dxgi.dll=$dx/x64/dxgi.dll d3dcompiler_47.dll=$wine/d3dcompiler_47.dll wined3d.dll=$wine/wined3d.dll vulkan-1.dll=$vkl/vulkan-1.dll vulkan_virtio.dll=$mesa/vulkan_virtio.dll virtio_icd.json=$mesa/virtio_icd.json" \
  APPPRE="$pre" "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${SEVEN_OUT:-} ]] && cp "$w/log" "$SEVEN_OUT/dxvk.log" 2>/dev/null; [[ -n ${SEVEN_OUT:-} ]] && cp "$w/out" "$SEVEN_OUT/dxvk.out"   # (a seven job: kept)
ok=1
for l in 'rulsw: app> d3d11tri: device 00000000' 'rulsw: app> d3d11tri: feature level b000' 'rulsw: app> d3d11tri: ok' \
         'rulsw: app status 0'; do
  grep -aqxF "$l" "$w/out" || { echo "dxvk-check: missing: $l"; ok=0; }
done
[[ -n ${SEVEN_OUT:-} && -f "$w/shot/NOT d3d11 triangle.ppm" ]] && cp "$w/shot/NOT d3d11 triangle.ppm" "$SEVEN_OUT/d3d11tri.ppm"
[[ -f "$w/shot/NOT d3d11 triangle.ppm" ]] || { echo "dxvk-check: no window \"NOT d3d11 triangle\" ($(cd "$w/shot" && ls))"; ok=0; }
grep -a 'd3d11tri:\|info:  \(DXVK\|Vulkan\|  \|Device\)\|err:\|warn:\|not implemented\|unhandled\|app status' "$w/out" | grep -av fixme | head -${DXVK_LINES:-40}
if ((ok)); then echo "dxvk-check: PASS"; else echo "dxvk-check: FAILED"; exit 1; fi
