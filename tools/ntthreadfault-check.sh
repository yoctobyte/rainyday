#!/usr/bin/env bash
# A DLL whose DllMain faults on DLL_THREAD_ATTACH (ticket 0139): user/ntthreadfault.c. ntdll catches the access
# violation in LdrpInitializeThread and the new thread runs its routine (exit code 5), as on Windows; the process
# ends with status 0 and no unhandled exception. Needs a real-SEH ntdll (0139); with the ISO's: 0140. One VM (the lock taken here).
#   tools/ntthreadfault-check.sh KERNEL BUSYBOX     (ROS_SYSTEM32, ROS_PATCHED as rulswtest's); KEEP=FILE: the VM's output kept
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-ntthreadfault.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
cc=${PECC:-x86_64-w64-mingw32-gcc}
$cc -O2 -Wall -DDLL -shared -o "$w/ntthreadfaultdll.dll" -Wl,--out-implib,"$w/libntthreadfaultdll.a" "$here/../user/ntthreadfault.c" || exit 1
$cc -O2 -Wall -o "$w/ntthreadfault.exe" "$here/../user/ntthreadfault.c" "$w/libntthreadfaultdll.a" || exit 1
flock /tmp/rainyday-vm.lock nice -n 10 env ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" APPSECS=30 \
  APPFILES="ntthreadfault.exe=$w/ntthreadfault.exe ntthreadfaultdll.dll=$w/ntthreadfaultdll.dll" \
  APPPRE="cp /tmp/ntthreadfault.exe /tmp/ntthreadfaultdll.dll ." APP="ntthreadfault.exe" \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${KEEP:-} ]] && cp "$w/out" "$KEEP"
ok=1
for l in 'value 7' 'thread ran' 'thread exit 5'; do
  grep -aqx "rulsw: app> ntthreadfault: $l" "$w/out" || { echo "ntthreadfault-check: missing: ntthreadfault: $l"; ok=0; }
done
grep -aqx 'rulsw: app status 0' "$w/out" || { echo "ntthreadfault-check: $(grep -a -m1 '^rulsw: app status' "$w/out" || echo 'no status'), not 0"; ok=0; }
grep -aq 'unhandled exception' "$w/out" && { echo "ntthreadfault-check: $(grep -a -m1 -o 'unhandled exception.*' "$w/out")"; ok=0; }
((ok)) && echo "ntthreadfault-check: PASS" || { echo "ntthreadfault-check: FAILED"; exit 1; }
