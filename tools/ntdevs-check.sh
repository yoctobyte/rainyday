#!/usr/bin/env bash
# NOT's device tree (ticket 0105): user/ntdevs.c, in rulswtest's APP mode with the services started (the
# PlugPlay service answers cfgmgr32 and setupapi). Walks the tree (cfgmgr32) and lists the present devices by
# class (setupapi), then starts Device Manager and keeps its picture. One VM (the lock taken here).
#   tools/ntdevs-check.sh KERNEL BUSYBOX [PICTURE.ppm]
#   ROS_SYSTEM32 as rulswtest's (default the ISO's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-devs.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/ntdevs.exe" "$here/../user/ntdevs.c" -lsetupapi || exit 1
mkdir -p "$w/shot"
flock /tmp/rainyday-vm.lock nice -n 10 env APPSTART=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=150 APPLOG="$w/not.log" APPSHOT="$w/shot" APPDLLS='devmgmt.exe' APP='ntdevs.exe show' APPFILES="ntdevs.exe=$w/ntdevs.exe" \
  APPPRE='cp /tmp/ntdevs.exe .' "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
for l in 'rulsw: app status 0' 'rulsw: app> device: Computer: ACPI x64-based PC' 'rulsw: app> devmgmt started'; do
  grep -aqxF "$l" "$w/out" || { echo "ntdevs-check: missing: $l"; ok=0; }
done
for c in Display Net Keyboard Mouse System; do  # (the VM's: QEMU's VGA and virtio-net, NOT's own input, the chipset)
  grep -aq "^rulsw: app> device: $c: " "$w/out" || { echo "ntdevs-check: no $c device"; ok=0; }
done
grep -aq '^rulsw: app> root: 0 ' "$w/out" || { echo "ntdevs-check: no root"; ok=0; }
t=$(grep -a -o 'app> tree: [0-9]*' "$w/out" | grep -o '[0-9]*$'); s=$(grep -a -o 'app> setupapi: [0-9]*' "$w/out" | grep -o '[0-9]*$')
[[ -n $t && $t -ge 6 && $t == "$s" ]] || { echo "ntdevs-check: tree ${t:-?} devices, setupapi ${s:-?}"; ok=0; }
grep -a 'app> \|not implemented\|unhandled' "$w/out" | grep -v 'app> registered'
pic=$w/shot/"ReactOS Device Manager.ppm"
[[ -f $pic ]] || { echo "ntdevs-check: no Device Manager window"; ok=0; }
[[ -n ${3:-} && -f $pic ]] && cp "$pic" "$3"
((ok)) || grep -a 'Failed to snap\|LdrpMapDll\|hard error' "$w/not.log"
if ((ok)); then echo "ntdevs-check: PASS"; else echo "ntdevs-check: FAILED"; exit 1; fi
