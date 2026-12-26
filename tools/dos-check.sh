#!/usr/bin/env bash
# DOS programs through NOT (ticket 0218): user/ntdos.c starts DOSOK.COM (a 65-byte .COM, its bytes below: it writes
# "DOS OK:" and its command tail to OUT.TXT) with CreateProcess and waits; NOT runs it through the DOS runner of
# the test-only overlay (tools/dos-overlay.sh: Alpine's dosbox-staging, headless), in rulswtest's APP mode.
#   tools/dos-check.sh KERNEL BUSYBOX
#   DOS_OVERLAY=dir (alp.tar, dosrun.sh; default tools/dos-overlay.sh's)
#   WOW32=dir (and ROS_SYSWOW64): ntdos 32-bit, WoW64's (0200)
#   DOS_LOG=file: the run's output kept; APPLOG=file: NOT's own (rulswtest's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"
ov=${DOS_OVERLAY:-/scratch/rainyday/us/dos-overlay}
[[ -f $ov/alp.tar ]] || "$here/dos-overlay.sh" "$ov" || exit 1
w=$(mktemp -d /tmp/dos-check.XXXXXX)
trap 'rm -rf "$w"' EXIT
a32=
if [[ -n ${WOW32:-} ]]; then          # (its i386 build: tools/wow32-build.sh's)
  cp "$WOW32/ntdos.exe" "$w/" || exit 1
else
  x86_64-w64-mingw32-gcc -O2 -Wall -o "$w/ntdos.exe" "$here/../user/ntdos.c" || exit 1
fi
# DOSOK.COM: create OUT.TXT, write "DOS OK:" then PSP 0x81's tail (length at 0x80), close, exit 7 (1: no file)
printf '%b' '\xb4\x3c\x31\xc9\xba\x32\x01\xcd\x21\x72\x22\x89\xc3\xb4\x40\xb9\x07\x00\xba\x3a\x01\xcd\x21\xb4\x40\x30\xed\x8a\x0e\x80\x00\xba\x81\x00\xcd\x21\xb4\x3e\xcd\x21\xb8\x07\x4c\xcd\x21\xb8\x01\x4c\xcd\x21OUT.TXT\x00DOS OK:' > "$w/DOSOK.COM"
(( $(wc -c < "$w/DOSOK.COM") == 65 )) || { echo "dos-check: DOSOK.COM is not 65 bytes"; exit 1; }
files="alp.tar=$ov/alp.tar dosrun.sh=$ov/dosrun.sh ntdos.exe=$w/ntdos.exe DOSOK.COM=$w/DOSOK.COM"
pre='mkdir -p /opt/alp && tar -xf /tmp/alp.tar -C /opt/alp && rm /tmp/alp.tar; cp /tmp/dosrun.sh /usr/lib/not/dosrun; chmod 755 /usr/lib/not/dosrun
cp /tmp/ntdos.exe /tmp/DOSOK.COM .'"${WOW32:+; cp /tmp/DOSOK.COM ../syswow64/}"   # (a 32-bit program's system32: syswow64)
flock /tmp/rainyday-vm.lock nice -n 10 env VMMEM=2G APPEXTRA=300 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=150 APP32DLLS="$a32" APP="ntdos.exe" APPFILES="$files" APPPRE="$pre" \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
ok=1
for l in 'rulsw: app> ntdos: ok' 'rulsw: app> ntdos: waited 0, exit 7' 'rulsw: app status 0'; do
  grep -aqxF "$l" "$w/out" || { echo "dos-check: missing: $l"; ok=0; }
done
grep -a 'ntdos:\|dosrun\|dosbox\|DOSBox\|not implemented\|unhandled' "$w/out" | head -30
[[ -n ${DOS_LOG:-} ]] && cp "$w/out" "$DOS_LOG"
if ((ok)); then echo "dos-check: PASS"; else echo "dos-check: FAILED"; exit 1; fi
