#!/usr/bin/env bash
# Vulkan through not-gpu, in rulswtest's VM (ticket 0169): user/ntvk.c -> the Khronos loader (vulkan-1.dll,
# tools/vulkan-loader-build.sh) -> the registry's HKLM\SOFTWARE\Khronos\Vulkan\Drivers (not/registry/machine.reg)
# -> Mesa's venus (vulkan_virtio.dll and virtio_icd.json in system32; tools/mesa-build.sh VENUS=1) -> NOT's
# \\.\NotGpu -> not-gpu -> virglrenderer's venus -> its render server -> a host Vulkan. The VM has no GPU: the
# host's Vulkan is lavapipe, from the test-only Alpine overlay (tools/notgpu-overlay.sh NOTGPU_VK=1); Rainyday's
# image is not changed. VM: 3 GiB (the overlay is 252 MB in its memory).
#   tools/notgpu-vk-check.sh KERNEL BUSYBOX     (VK_ARGS=debug: venus's own diagnostics in the output)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
mesa=${MESA_OUT:-${MESA_DIR:-/scratch/rainyday/us/mesa}/out-venus}   # (MESA_DIR: seven-run.sh's)
vkl=${VULKAN_OUT:-/scratch/rainyday/us/vulkan/out}
ov=${NOTGPU_VK_OVERLAY:-/scratch/rainyday/us/notgpu-overlay-vk}
hdr=${VULKAN_HEADERS:-/scratch/rainyday/us/vulkan/build-headers-1.3.289/inst/include}
[[ -f $mesa/vulkan_virtio.dll ]] || VENUS=1 "$here/mesa-build.sh" "$mesa" || exit 1
[[ -f $vkl/vulkan-1.dll ]] || "$here/vulkan-loader-build.sh" "$vkl" || exit 1
[[ -f $ov/alp.tar ]] || NOTGPU_VK=1 "$here/notgpu-overlay.sh" "$ov" || exit 1
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-notgpu-vk.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
cc=${PECC:-x86_64-w64-mingw32-gcc}
$cc -O2 -Wall -I"$hdr" -o "$w/ntvk.exe" "$here/../user/ntvk.c" || exit 1
s32=/usr/lib/not/c/ReactOS/system32
pre='mkdir -p /opt/alp && tar -xf /tmp/alp.tar -C /opt/alp && rm /tmp/alp.tar; cp /tmp/not-gpu.sh /usr/lib/not/not-gpu.real; chmod 755 /usr/lib/not/not-gpu.real
printf "#!/bin/sh\nNOTGPU_LOG=@LOG@ /usr/lib/not/not-gpu.real; echo \"not-gpu \$\$: exit status \$?\" >&2\n" > /usr/lib/not/not-gpu; chmod 755 /usr/lib/not/not-gpu
cp /tmp/vulkan_virtio.dll /tmp/virtio_icd.json '"$s32"'/; cp /tmp/vulkan-1.dll /tmp/ntvk.exe .'
[[ -n ${VK_DXGI:-} ]] && pre+='; cp /tmp/dxgi.dll .'   # (VK_DXGI=a dxgi.dll, DXVK's: beside ntvk, for "ntvk dxgi")
pre=${pre//@LOG@/${NOTGPU_LOG:-}}     # (NOTGPU_LOG=debug: all of virglrenderer's messages in NOT's log)
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=3G APPSECS=${VK_SECS:-120} APPEXTRA=300 APP="ntvk.exe ${VK_ARGS:-}" APPDLLS='cfgmgr32.dll advapi32.dll user32.dll gdi32.dll' APPLOG="$w/log" \
  APPFILES="alp.tar=$ov/alp.tar not-gpu.sh=$ov/not-gpu.sh ntvk.exe=$w/ntvk.exe vulkan-1.dll=$vkl/vulkan-1.dll vulkan_virtio.dll=$mesa/vulkan_virtio.dll virtio_icd.json=$mesa/virtio_icd.json${VK_DXGI:+ dxgi.dll=$VK_DXGI}" \
  APPPRE="$pre" "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${SEVEN_OUT:-} ]] && cp "$w/out" "$SEVEN_OUT/vk.out" && cp "$w/log" "$SEVEN_OUT/vk.log" 2>/dev/null   # (a seven job: kept)
grep -a 'ntvk:\|app status\|not-gpu \|venus\|MESA\|vtest' "$w/out" | head -${VK_LINES:-30}
grep -a 'not-gpu\|virgl\|vtest\|venus\|not implemented' "$w/log" 2>/dev/null | sort | uniq -c | sort -rn | head -${VK_LOGLINES:-15}
ok=1
grep -aq 'rulsw: app> ntvk: device .*llvmpipe' "$w/out" || { echo "notgpu-vk: no lavapipe device through venus"; ok=0; }
grep -aqx 'rulsw: app> ntvk: fill ok' "$w/out" || { echo "notgpu-vk: the GPU's fill not read back"; ok=0; }
grep -aqx 'rulsw: app> ntvk: ok' "$w/out" || { echo "notgpu-vk: ntvk not ok"; ok=0; }
grep -aq 'rulsw: app status 0' "$w/out" || { echo "notgpu-vk: ntvk's status not 0"; ok=0; }
if ((ok)); then echo "notgpu-vk: PASS"; else echo "notgpu-vk: FAILED"; exit 1; fi
