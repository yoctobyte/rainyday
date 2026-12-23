#!/usr/bin/env bash
# Direct3D 11 through DXVK on venus, in rulswtest's VM (ticket 0169): user/d3d11tri.c (a red triangle over a blue
# clear, read back from the back buffer) with DXVK's d3d11 and dxgi beside it (not/upstream.conf's DXVK_VERSION, its
# release's x64 DLLs) and Wine's d3dcompiler_47 (its shaders; it imports wined3d, which carries vkd3d-shader), DXVK on the Khronos loader (vulkan-1.dll) and Mesa's
# venus (vulkan_virtio.dll, the registry's driver) over NOT's \\.\NotGpu to not-gpu on the host's Vulkan: in the VM
# lavapipe, from the test-only overlay (tools/notgpu-overlay.sh NOTGPU_VK=1), as tools/notgpu-vk-check.sh.
# Checks the device, feature level 11_0, the picture and the window. VM: 3 GiB.
#   tools/dxvk-check.sh KERNEL BUSYBOX     (DXVK_HUD etc. not passed; DXVK's log is on the program's stderr)
#   DXVK_APP=d3ddemo: user/d3ddemo.c instead (Direct3D 9: DXVK's d3d9; a lit, textured cube, 20 s; DXVK_ENV not
#             passed to it): its device, its own picture checks ("d3ddemo: ok") and its window
#   WINE_PE=dir: Wine's x86_64 PE DLLs (d3dcompiler_47; default tools/wine-build.sh's)  DXVK_DIR=DXVK's DLLs (x64/):
#     default tools/dxvk-build.sh's (DXVK_SRC_OUT) where built, else the pinned release's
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
src=${DXVK_SRC_OUT:-/scratch/rainyday/us/dxvk-src/out}   # (tools/dxvk-build.sh's, from source: the default where built)
[[ -z $dx && -f $src/x64/d3d11.dll ]] && dx=$src
if [[ -z $dx ]]; then                   # (else the pinned release, fetched once, its SHA-256 checked)
  dw=${DXVK_WORK:-${APPS_CACHE:-/scratch/rainyday/us}/dxvk}
  mkdir -p "$dw" && tar=$dw/dxvk-$ver.tar.gz
  [[ -f $tar ]] || curl -sSfL -o "$tar" "https://github.com/doitsujin/dxvk/releases/download/v$ver/dxvk-$ver.tar.gz" || exit 1
  echo "$sha  $tar" | sha256sum -c --quiet || { echo "dxvk-check: $tar is not the release pinned here"; exit 1; }
  [[ -d $dw/dxvk-$ver ]] || tar -C "$dw" -xzf "$tar" || exit 1
  dx=$dw/dxvk-$ver
fi
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-dxvk.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
app=${DXVK_APP:-d3d11tri}
case $app in
  d3d11tri) ${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/$app.exe" "$here/../user/d3d11tri.c" -ld3d11 -ld3dcompiler_47 -ldxguid -lgdi32 || exit 1
            dlls='d3d11 dxgi d3dcompiler_47 wined3d' args="${DXVK_FRAMES:-30}${DXVK_ENV:+ $DXVK_ENV}" win='NOT d3d11 triangle'
            want=('d3d11tri: device 00000000' 'd3d11tri: feature level b000' 'd3d11tri: ok') ;;
  d3ddemo)  ${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/$app.exe" "$here/../user/d3ddemo.c" -ld3d9 -lgdi32 -lm || exit 1
            dlls='d3d9' args=20 win='NOT d3d9 demo' want=('d3ddemo: device 00000000' 'd3ddemo: ok') ;;
  *) echo "dxvk-check: DXVK_APP: d3d11tri or d3ddemo"; exit 2 ;;
esac
files="$app.exe=$w/$app.exe" cps="/tmp/$app.exe"
for d in $dlls; do
  case $d in d3dcompiler_47|wined3d) f=$wine/$d.dll ;; *) f=$dx/x64/$d.dll ;; esac
  files+=" $d.dll=$f" cps+=" /tmp/$d.dll"
done
s32=/usr/lib/not/c/ReactOS/system32
pre='mkdir -p /opt/alp && tar -xf /tmp/alp.tar -C /opt/alp && rm /tmp/alp.tar; cp /tmp/not-gpu.sh /usr/lib/not/not-gpu; chmod 755 /usr/lib/not/not-gpu
cp /tmp/vulkan_virtio.dll /tmp/virtio_icd.json '"$s32"'/; cp /tmp/vulkan-1.dll .; mkdir -p /usr/lib/not/c/dxvk; cp '"$cps"' /usr/lib/not/c/dxvk/'
# (the program and DXVK in a folder of their own, C:\\dxvk, as on Windows: in system32 the loader's DXGI adapter search
#  loads system32's dxgi.dll, DXVK's, which calls the loader back and spins on its lock)
[[ -n ${DXVK_DUMP:-} ]] && pre+="; (sleep $DXVK_DUMP; kill -USR2 \$(pidof not)) &"   # (DXVK_DUMP=secs: NOT's unanswered calls then, in its log)
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=3G APPEXTRA=300 APPWINRT=1 APPSECS=${DXVK_SECS:-150} APPSHOT="$w/shot" APPLOG="$w/log" \
  APPDLLS='advapi32.dll gdi32.dll user32.dll cfgmgr32.dll opengl32.dll' APP="../../dxvk/$app.exe $args" \
  APPFILES="alp.tar=$ov/alp.tar not-gpu.sh=$ov/not-gpu.sh $files vulkan-1.dll=$vkl/vulkan-1.dll vulkan_virtio.dll=$mesa/vulkan_virtio.dll virtio_icd.json=$mesa/virtio_icd.json" \
  APPPRE="$pre" "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${SEVEN_OUT:-} ]] && cp "$w/log" "$SEVEN_OUT/dxvk-$app.log" 2>/dev/null; [[ -n ${SEVEN_OUT:-} ]] && cp "$w/out" "$SEVEN_OUT/dxvk-$app.out"   # (a seven job: kept)
ok=1
for l in "${want[@]/#/rulsw: app> }" 'rulsw: app status 0'; do
  grep -aqxF "$l" "$w/out" || { echo "dxvk-check: missing: $l"; ok=0; }
done
[[ -n ${SEVEN_OUT:-} && -f "$w/shot/$win.ppm" ]] && cp "$w/shot/$win.ppm" "$SEVEN_OUT/$app.ppm"
[[ -f "$w/shot/$win.ppm" ]] || { echo "dxvk-check: no window \"$win\" ($(cd "$w/shot" && ls))"; ok=0; }
grep -a "$app:"'\|info:  \(DXVK\|Vulkan\|Device\)\|err:\|warn:\|not implemented\|unhandled\|app status' "$w/out" | grep -av fixme | head -${DXVK_LINES:-40}
if ((ok)); then echo "dxvk-check: PASS"; else echo "dxvk-check: FAILED"; exit 1; fi
