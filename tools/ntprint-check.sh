#!/usr/bin/env bash
# Printing through the spooler to a file printer (ticket 0134): user/ntprint.c sends a RAW job to NOT's
# "File Printer" (its port the file C:\print.prn) in APP mode with NOT's services started as at a real start (APPSTART=1: the
# Spooler); the job goes winspool -> RPC -> spoolsv.exe -> localspl -> winprint -> localmon into the port, the file C:\print.prn,
# whose bytes are then checked from Linux. One VM (the lock taken here).
#   tools/ntprint-check.sh KERNEL BUSYBOX     (ROS_SYSTEM32 as rulswtest's; default the ISO's extracted system32)
#   TRACE=1: NOT's verbose log from the program's start (tools/unwind.py's stack dumps); KEEP=FILE: the VM's output kept
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-print.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -municode -O2 -Wall -o "$w/ntprint.exe" "$here/../user/ntprint.c" -lwinspool -ladvapi32 || exit 1
cat > "$w/post.sh" <<'EOS'
f=/usr/lib/not/c/print.prn
if [ -f $f ]; then echo "size $(wc -c < $f)"; head -1 $f | tr -d '\r'; tail -c 26 $f; echo; else echo "no $f"; fi
EOS
flock /tmp/rainyday-vm.lock nice -n 10 env APPSTART=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" APPSECS=150 \
  APPDLLS='winspool.drv' APPFILES="ntprint.exe=$w/ntprint.exe post.sh=$w/post.sh" APPPRE="cp /tmp/ntprint.exe .${TRACE:+ && kill -USR1 \$(pidof not)}" \
  APPPOST='. /tmp/post.sh' APP='ntprint.exe' "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${KEEP:-} ]] && cp "$w/out" "$KEEP"
ok=1   # (the page: a line of 19 bytes, then letters a..z over: the last 26 end in 'w')
for l in 'rulsw: app status 0' 'rulsw: app> ntprint: Spooler running' 'rulsw: app> ntprint: jobs left 0' 'rulsw: app> ntprint: ok' \
         'rulsw: bg-post.out> size 65536' 'rulsw: bg-post.out> rainyday print ok' 'rulsw: bg-post.out> xyzabcdefghijklmnopqrstuvw'; do
  grep -aqxF "$l" "$w/out" || { echo "ntprint-check: missing: $l"; ok=0; }
done
grep -a 'ntprint:\|bg-post.out>' "$w/out"
if ((ok)); then echo "ntprint-check: PASS"; else echo "ntprint-check: FAILED"; exit 1; fi
