#!/usr/bin/env bash
# 0120's real-GPU test on the NUC (HD 6000 under Rainyday through drmhost, 0087): Windows programs' 3D through NOT
# and not-gpu on the GPU's render node (Mesa's iris), headless (NOT_DISPLAY=ppm: the programs read their own
# pixels back). Programs: ntgl (GL, its renderer named), d3ddemo (Direct3D 9), d3d11tri (Direct3D 11), d2drect
# (Direct2D), all on Wine 11.0's DLLs over Mesa's virgl (tools/mesa-build.sh NOTGPU=1).
#   tools/notgpu-nuc.sh prepare [DIR]   the payload, on plexus (default /scratch/rainyday/us/notgpu-nuc): each
#                                       build under a memory cap and a timeout; nothing touches the NUC
#   NUC_GO=yes tools/notgpu-nuc.sh run [DIR]
#                                       the owner's go only (poke 12-14: "don't run it before they say go"): boots
#                                       the NUC into Rainyday once (nuc boot rainyday), unpacks the payload in its
#                                       RAM root (no disk touched), runs the test, reboots it (back to Alpine, its
#                                       default); the result in DIR/run.out, checked here
# Agree the NUC slot with the kernel session first (rainyday): it boots the NUC too. Whatever Rainyday image the
# NUC has is the one run (its uname said in the result); a head build there is rainyday's (mklive).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
what=${1:?prepare or run}
P=${2:-/scratch/rainyday/us/notgpu-nuc}
cap() { systemd-run --user --scope -p MemoryMax="${CAP:-8G}" -q timeout -k 5 "$@"; }   # (owner 12-14: memory cap + timeout)

prepare() {
  local mesa=/scratch/rainyday/us/mesa/out-notgpu ov=/scratch/rainyday/us/notgpu-overlay-hw wine=/scratch/rainyday/us/wine/out
  cap 3600 "$here/wine-build.sh" "$wine" || return 1
  [[ -f $mesa/opengl32.dll ]] || NOTGPU=1 cap 3600 "$here/mesa-build.sh" "$mesa" || return 1
  [[ -f $ov/alp.tar ]] || NOTGPU_HW=1 cap 3600 "$here/notgpu-overlay.sh" "$ov" || return 1
  rm -rf "$P/root" && mkdir -p "$P/root"
  ROS_SYSTEM32=${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32} MESA_OUT=$mesa WINE_OUT=$wine X11=0 \
    cap 1800 "$here/not-bundle.sh" "$P/root" cmd.exe || return 1
  mkdir -p "$P/root/opt/alp" "$P/root/tmp/ngt"
  tar -C "$P/root/opt/alp" -xf "$ov/alp.tar"
  install -m 755 "$ov/not-gpu.sh" "$P/root/usr/lib/not/not-gpu"
  local cc=${PECC:-x86_64-w64-mingw32-gcc} t=$P/root/tmp/ngt
  $cc -O2 -Wall -o "$t/ntgl.exe" "$here/../user/ntgl.c" -lopengl32 -lgdi32 &&
  $cc -O2 -Wall -o "$t/d3ddemo.exe" "$here/../user/d3ddemo.c" -ld3d9 -lgdi32 -lm &&
  $cc -O2 -Wall -o "$t/d3d11tri.exe" "$here/../user/d3d11tri.c" -ld3d11 -ld3dcompiler_47 -ldxguid -lgdi32 &&
  $cc -O2 -Wall -o "$t/d2drect.exe" "$here/../user/d2drect.c" -ld2d1 -ld3d11 -ldxguid -lgdi32 || return 1
  chmod 755 "$t"/*.exe
  cat > "$P/root/tmp/ngt/run.sh" <<'R'
#!/bin/sh
# on the NUC, under Rainyday: NOT headless, not-gpu on the render node, the four programs, each line said
echo "ngt: $(uname -a)"
echo "ngt: render nodes: $(ls /dev/dri 2>&1 | tr '\n' ' ')"
mkdir -p /tmp/disp /usr/lib/not/c/ReactOS/system32/config
export EGL_LOG_LEVEL=debug MESA_DEBUG=1   # (not-gpu's EGL and GBM say why, in NOT's log)
dmesg 2>/dev/null | grep -ai "drm\|i915" | tail -8 | sed "s/^/ngt: kmsg: /"
NOT_START=0 NOT_DISPLAY=ppm:/tmp/disp NOT_PPM_WORKAREA="0 0 1024 728" not > /tmp/not.log 2>&1 &
i=0; while ! grep -q ready /tmp/not.log && [ $i -lt 100 ]; do usleep 100000; i=$((i+1)); done
grep -q ready /tmp/not.log || { echo "ngt: NOT did not start"; tail -5 /tmp/not.log; exit 1; }
cd /usr/lib/not/c/ReactOS/system32 && cp /tmp/ngt/*.exe .
for p in "ntgl.exe" "d3ddemo.exe 60" "d3d11tri.exe 600" "d2drect.exe"; do
  timeout -s KILL 150 ./$p > /tmp/ngt/out 2>&1; s=$?
  sed "s/^/ngt: /" /tmp/ngt/out | grep -v "^ngt: [0-9a-f]*:fixme:" ; echo "ngt: ${p%%.exe*} status $s"
done
echo "ngt: not-gpu: $(grep -c 'not-gpu' /tmp/not.log) lines in NOT's log"; grep -ai 'not-gpu\|virgl\|egl\|gbm\|mesa\|libdrm\|dri' /tmp/not.log | sort | uniq -c | sort -rn | head -40 | sed 's/^/ngt: log: /'
echo "ngt: end"
R
  chmod 755 "$P/root/tmp/ngt/run.sh"
  tar -C "$P/root" -czf "$P/payload.tgz" . || return 1
  echo "notgpu-nuc: payload $P/payload.tgz ($(du -h "$P/payload.tgz" | cut -f1)); to run: NUC_GO=yes $0 run $P"
}

run() {
  [[ ${NUC_GO:-} == yes ]] || { echo "notgpu-nuc: run needs NUC_GO=yes (the owner's go)"; return 2; }
  [[ -f $P/payload.tgz ]] || { echo "notgpu-nuc: no payload: $0 prepare $P first"; return 1; }
  [[ $(nuc which) == alpine ]] || { echo "notgpu-nuc: the NUC is not in Alpine ($(nuc which)): someone else's run?"; return 1; }
  nuc boot rainyday
  local i=0; sleep 30
  until [[ $(nuc which) == rainyday ]]; do ((++i > 30)) && { echo "notgpu-nuc: Rainyday did not come up"; return 1; }; sleep 5; done
  timeout -k 5 300 nuc ssh 'tar -xzf - -C /' < "$P/payload.tgz" || { echo "notgpu-nuc: unpacking failed"; nuc ssh reboot; return 1; }
  timeout -k 5 900 nuc ssh 'sh /tmp/ngt/run.sh' > "$P/run.out" 2>&1
  nuc ssh reboot || true                # (back to Alpine, the default: a one-shot)
  cat "$P/run.out"
  local ok=1 l
  for l in 'ngt: ntgl status 0' 'ngt: d3ddemo: ok' 'ngt: d3ddemo status 0' 'ngt: d3d11tri: feature level b000' \
           'ngt: d3d11tri: ok' 'ngt: d2drect: ok' 'ngt: end'; do
    grep -aqF -- "$l" "$P/run.out" || { echo "notgpu-nuc: missing: $l"; ok=0; }
  done
  grep -aq 'ngt: ntgl: .*virgl' "$P/run.out" || { echo "notgpu-nuc: ntgl's GL is not virgl"; ok=0; }
  grep -aiq 'ngt: ntgl: .*\(intel\|iris\|HD Graphics\)' "$P/run.out" || echo "notgpu-nuc: note: the host's GPU not named in ntgl's renderer"
  grep -a 'd3ddemo: .*frames' "$P/run.out"   # (vs 84 a second on llvmpipe in the VM, 0145)
  if ((ok)); then echo "notgpu-nuc: PASS"; else echo "notgpu-nuc: FAILED"; return 1; fi
}

case $what in
  prepare) prepare ;;
  run) run ;;
  *) echo "notgpu-nuc: prepare or run"; exit 2 ;;
esac
