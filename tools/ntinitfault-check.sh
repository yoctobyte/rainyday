#!/usr/bin/env bash
# A DLL whose DllMain faults at process start (ticket 0138): user/ntinitfault.c. ntdll catches the access
# violation in LdrpRunInitializeRoutines, and the process must end with STATUS_DLL_INIT_FAILED (0xc0000142: the
# shell sees its low byte, 66), with no fault in the dispatch or the unwind (was, for a filter like it: one
# in RtlVirtualUnwind or in the filter itself, through the caller's rbp). One VM (the lock taken here).
#   tools/ntinitfault-check.sh KERNEL BUSYBOX     (ROS_SYSTEM32, ROS_PATCHED as rulswtest's); KEEP=FILE: the VM's output kept
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-ntinitfault.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
cc=${PECC:-x86_64-w64-mingw32-gcc}
$cc -O2 -Wall -DDLL -shared -o "$w/ntinitfaultdll.dll" -Wl,--out-implib,"$w/libntinitfaultdll.a" "$here/../user/ntinitfault.c" || exit 1
$cc -O2 -Wall -o "$w/ntinitfault.exe" "$here/../user/ntinitfault.c" "$w/libntinitfaultdll.a" || exit 1
flock /tmp/rainyday-vm.lock nice -n 10 env ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" APPSECS=30 \
  APPFILES="ntinitfault.exe=$w/ntinitfault.exe ntinitfaultdll.dll=$w/ntinitfaultdll.dll" \
  APPPRE="cp /tmp/ntinitfault.exe /tmp/ntinitfaultdll.dll ." APP="ntinitfault.exe" \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${KEEP:-} ]] && cp "$w/out" "$KEEP"
ok=1
grep -aqx 'rulsw: app status 66' "$w/out" || { echo "ntinitfault-check: $(grep -a -m1 '^rulsw: app status' "$w/out" || echo 'no status'), not 66"; ok=0; }
grep -a 'unhandled exception' "$w/out" | grep -avq 'unhandled exception 0xc0000142 ' && {   # (its own status, ending it: fine)
  echo "ntinitfault-check: $(grep -a -o 'unhandled exception.*' "$w/out" | grep -av 'exception 0xc0000142 ' | head -1)"; ok=0; }
grep -aq 'ntinitfault: ran' "$w/out" && { echo "ntinitfault-check: it ran"; ok=0; }
((ok)) && echo "ntinitfault-check: PASS" || { echo "ntinitfault-check: FAILED"; exit 1; }
