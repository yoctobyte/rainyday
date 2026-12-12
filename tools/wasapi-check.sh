#!/usr/bin/env bash
# WASAPI through NOT's mmdevapi (ticket 0124), in rulswtest's VM: user/ntwasapi.c in APP mode (its imports, ole32
# and COM's, staged as ReactOS's system32 has them; mmdevapi.dll, notaud.drv and not-audio as always), not-audio's
# file backend keeping the samples. Checks the endpoint, its format, the tone drained and its position, the
# endpoint volume, and that what not-audio took is what the program gave (bytes, FNV-1a hash).
#   tools/wasapi-check.sh KERNEL BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-wasapi.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/ntwasapi.exe" "$here/../user/ntwasapi.c" -lole32 -luuid || exit 1
flock /tmp/rainyday-vm.lock nice -n 10 env ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=40 APP='ntwasapi.exe' APPFILES="ntwasapi.exe=$w/ntwasapi.exe" APPPRE='cp /tmp/ntwasapi.exe .' \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
grep -a 'rulsw: app status\|rulsw: app> ntwasapi' "$w/out"
fail=0
need() { grep -aq -- "$1" "$w/out" || { echo "wasapi-check: missing: $1"; fail=1; }; }
need '^rulsw: app status 0$'
need '^rulsw: app> ntwasapi: render default 0, 1 render endpoints, capture default 0x80070490$'
need '^rulsw: app> ntwasapi: "NOT Speakers"$'
need '^rulsw: app> ntwasapi: 48000 Hz, 2 channels, 32 bits, initialized 0, buffer 4800 frames$'
need '^rulsw: app> ntwasapi drained 1, position 24000 of 24000 frames (frequency 48000), stopped 0$'
need '^rulsw: app> ntwasapi endpoint volume set 0.25 read 0.25$'
n=$(grep -a '^rulsw: app> ntwasapi tone' "$w/out" | sed -n 's/.* \([0-9]*\) bytes, hash \([0-9a-f]*\)$/\1 bytes, hash \2/p')
[[ -n $n ]] && grep -aq "^rulsw: app> ntwasapi: audio: close .*: 48000 Hz, 2 channels, 32 bits float, $n\$" "$w/out" ||
  { echo "wasapi-check: not-audio's record differs from the program's tone ($n)"; fail=1; }
need '^rulsw: app> ntwasapi: done$'
[[ $fail == 0 ]] && echo "wasapi-check: PASS" || echo "wasapi-check: FAILED"
exit $fail
