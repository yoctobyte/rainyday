#!/usr/bin/env bash
# The whole 3D chain through not-gpu, in rulswtest's VM (ticket 0120): a Windows program's GL in Mesa's virgl
# (tools/mesa-build.sh NOTGPU=1) -> NOT's \\.\NotGpu -> not-gpu -> virglrenderer -> a GL. The VM has no GPU, so
# not-gpu runs from the test-only Alpine overlay (tools/notgpu-overlay.sh: Alpine's prebuilt llvmpipe); Rainyday's
# image is not changed. user/ntgl.c (its renderer named, pixels read back) and user/d3ddemo.c (Direct3D 9 on
# wined3d on that GL). VM: 3 GiB (the overlay is 236 MB in its memory).
#   tools/notgpu-e2e-check.sh KERNEL BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
mesa=${MESA_OUT:-${MESA_DIR:-/scratch/rainyday/us/mesa}/out-notgpu}   # (MESA_DIR: seven-run.sh's)
ov=${NOTGPU_OVERLAY:-/scratch/rainyday/us/notgpu-overlay}
[[ -f $mesa/opengl32.dll ]] || NOTGPU=1 "$here/mesa-build.sh" "$mesa" || exit 1
[[ -f $ov/alp.tar ]] || "$here/notgpu-overlay.sh" "$ov" || exit 1
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-notgpu-e2e.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
cc=${PECC:-x86_64-w64-mingw32-gcc}
$cc -O2 -Wall -o "$w/d3ddemo.exe" "$here/../user/d3ddemo.c" -ld3d9 -lgdi32 -lm || exit 1
$cc -O2 -Wall -o "$w/ntgl.exe" "$here/../user/ntgl.c" -lopengl32 -lgdi32 || exit 1
pre='mkdir -p /opt/alp && tar -xf /tmp/alp.tar -C /opt/alp && rm /tmp/alp.tar; cp /tmp/not-gpu.sh /usr/lib/not/not-gpu.real; chmod 755 /usr/lib/not/not-gpu.real
printf "#!/bin/sh\nNOTGPU_LOG=@LOG@ /usr/lib/not/not-gpu.real; echo \"not-gpu \$\$: exit status \$?\" >&2\n" > /usr/lib/not/not-gpu; chmod 755 /usr/lib/not/not-gpu
/usr/lib/not/not-gpu.real 3< /dev/null > /tmp/bg-notgpu.out 2>&1; echo "not-gpu alone: status $?" >> /tmp/bg-notgpu.out
cp /tmp/d3ddemo.exe /tmp/ntgl.exe /tmp/opengl32.dll /tmp/libgallium_wgl.dll .
timeout -s KILL 120 ./ntgl.exe > /tmp/bg-ntgl.out 2>&1; echo "ntgl status $?" >> /tmp/bg-ntgl.out'
# E2E_KILL=SECS: not-gpu killed that long into d3ddemo (a helper's death mid-frame): the program goes on and
# ends by itself, Mesa's one line said (not the pictures: rendering stops)
kill=${E2E_KILL:-}
[[ -n $kill ]] && pre+="
(sleep $kill; pkill -KILL -f not-gpu; echo 'e2e: not-gpu killed' > /dev/console) &"
pre=${pre//@LOG@/${NOTGPU_LOG:-}}     # (NOTGPU_LOG=debug: all of virglrenderer's messages in NOT's log)
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=3G APPWINRT=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=120 APPEXTRA=300 APPDLLS='d3d9.dll' APP='d3ddemo.exe 60' APPLOG="$w/log" \
  APPFILES="alp.tar=$ov/alp.tar not-gpu.sh=$ov/not-gpu.sh d3ddemo.exe=$w/d3ddemo.exe ntgl.exe=$w/ntgl.exe opengl32.dll=$mesa/opengl32.dll libgallium_wgl.dll=$mesa/libgallium_wgl.dll" \
  APPPRE="$pre" "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${SEVEN_OUT:-} ]] && cp "$w/out" "$SEVEN_OUT/e2e.out" && cp "$w/log" "$SEVEN_OUT/e2e.log" 2>/dev/null   # (a seven job: kept)
grep -a 'bg-ntgl.out>\|bg-notgpu.out>\|d3ddemo:\|virgl\|app status\|e2e: not-gpu killed' "$w/out"
grep -a 'not-gpu\|virgl\|vtest' "$w/log" 2>/dev/null | head -${E2E_LOGLINES:-10}
ok=1
if [[ -n $kill ]]; then
  grep -aq 'rulsw: app status 0' "$w/out" || { echo "notgpu-e2e: d3ddemo did not end by itself"; ok=0; }
  grep -aq 'rulsw: app> virgl: the rendering server is gone' "$w/out" || { echo "notgpu-e2e: no lost-server line"; ok=0; }
  grep -aq 'rulsw: app> .*d3ddemo: [0-9]* frames in' "$w/out" || { echo "notgpu-e2e: d3ddemo's frame count missing"; ok=0; }
  if ((ok)); then echo "notgpu-e2e: PASS (not-gpu killed after ${kill}s; the program went on)"; exit 0; fi
  echo "notgpu-e2e: FAILED"; exit 1
fi
grep -aq 'rulsw: bg-notgpu.out> not-gpu alone: status 0' "$w/out" || { echo "notgpu-e2e: not-gpu does not start in the VM"; ok=0; }
grep -aq 'rulsw: bg-ntgl.out> ntgl: .*virgl' "$w/out" || { echo "notgpu-e2e: ntgl's GL is not virgl"; ok=0; }
grep -aq 'rulsw: bg-ntgl.out> ntgl: window at the middle 0000ff, at a corner ff0000' "$w/out" || { echo "notgpu-e2e: ntgl's picture wrong"; ok=0; }
grep -aqx 'rulsw: app> d3ddemo: ok' "$w/out" || { echo "notgpu-e2e: d3ddemo not ok"; ok=0; }
grep -aq 'the rendering server is gone' "$w/out" && { echo "notgpu-e2e: not-gpu went away"; ok=0; }
if ((ok)); then echo "notgpu-e2e: PASS"; else echo "notgpu-e2e: FAILED"; exit 1; fi
