#!/usr/bin/env bash
# A program with a missing import (ticket 0135): user/ntmissing.c imports kernel32.dll's RainydayNoSuchExport,
# which no kernel32 has. The loader raises hard error 0xc0000139 and the process must end with that status (its
# low byte 0x39, 57, as the shell sees it), with no fault after it (was: 0xc0000005 in RtlVirtualUnwind).
# One VM (the lock taken here).
#   tools/ntmissing-check.sh KERNEL BUSYBOX     (ROS_SYSTEM32, ROS_PATCHED as rulswtest's); KEEP=FILE: the VM's output kept
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-ntmissing.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
printf 'LIBRARY kernel32.dll\nEXPORTS\nRainydayNoSuchExport\n' > "$w/missing.def"
x86_64-w64-mingw32-dlltool -d "$w/missing.def" -l "$w/libmissing.a" || exit 1
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/ntmissing.exe" "$here/../user/ntmissing.c" "$w/libmissing.a" || exit 1
flock /tmp/rainyday-vm.lock nice -n 10 env ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" APPSECS=30 \
  APPFILES="ntmissing.exe=$w/ntmissing.exe" APPPRE="cp /tmp/ntmissing.exe ." APP="ntmissing.exe" \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${KEEP:-} ]] && cp "$w/out" "$KEEP"
ok=1
grep -aqx 'rulsw: app status 57' "$w/out" || { echo "ntmissing-check: $(grep -a -m1 '^rulsw: app status' "$w/out" || echo 'no status'), not 57"; ok=0; }
grep -aq 'hard error 0xc0000139' "$w/out" || { echo "ntmissing-check: no hard error 0xc0000139"; ok=0; }
grep -a 'unhandled exception' "$w/out" | grep -avq 'unhandled exception 0xc0000139 ' && {   # (its own status, ending it: fine)
  echo "ntmissing-check: $(grep -a -o 'unhandled exception.*' "$w/out" | grep -av 'exception 0xc0000139 ' | head -1)"; ok=0; }
grep -aq 'ntmissing: ran' "$w/out" && { echo "ntmissing-check: it ran"; ok=0; }
((ok)) && echo "ntmissing-check: PASS" || { echo "ntmissing-check: FAILED"; exit 1; }
