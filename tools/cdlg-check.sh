#!/usr/bin/env bash
# The common dialogs from the host desktop (ticket 0122), as programs call them, in rulswtest's VM with Rainyday's
# patched ReactOS DLLs (APPWINRT=1: the patched shell32 needs the patched kernel32): user/ntcdlg.c asks, not-ppm
# logs each question and answers it with the "choose" lines below (in order, paced: each question comes at once).
#   tools/cdlg-check.sh KERNEL BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-cdlg.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/ntcdlg.exe" "$here/../user/ntcdlg.c" -lshell32 -lole32 -luuid -lcomdlg32 || exit 1
cat > "$w/in" <<I
sleep 3
choose /usr/lib/not/c/ReactOS/system32
sleep 2
choose-cancel
sleep 2
choose /var/lib/not/machine.reg
sleep 2
choose /tmp/fresh
sleep 2
choose /usr/lib/not/c/ReactOS/system32
sleep 2
choose #336699
sleep 2
choose 7
sleep 2
choose-cancel
I
flock /tmp/rainyday-vm.lock nice -n 10 env APPWINRT=1 ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=60 APPDLLS='comdlg32.dll' APP='ntcdlg.exe' APPIN="$w/in" APPLOG="$w/log" APPFILES="ntcdlg.exe=$w/ntcdlg.exe" \
  APPPRE='cp /tmp/ntcdlg.exe .' "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${CDLG_OUT:-} ]] && cp "$w/out" "$CDLG_OUT" && cp "$w/log" "$CDLG_OUT.log"   # (CDLG_OUT=FILE: the VM's whole output kept)
grep -a 'rulsw: app status\|rulsw: app> ntcdlg' "$w/out"; grep -a 'not-ppm: file dialog' "$w/log"
fail=0
need() { grep -aq -- "$1" "$w/out" || { echo "cdlg-check: missing: $1"; fail=1; }; }
needlog() { grep -aq -- "$1" "$w/log" || { echo "cdlg-check: missing in NOT's log: $1"; fail=1; }; }   # (APPLOG's: the whole log)
need '^rulsw: app status 0$'
needlog '^not-ppm: file dialog folder flags 0 filter 0: "Pick a folder" "/usr/lib/not/c/ReactOS" ""$'
need '^rulsw: app> ntcdlg: 1 folder C:\\ReactOS\\system32 name system32$'
need '^rulsw: app> ntcdlg: 2 none$'
needlog '^not-ppm: file dialog open flags 2 filter 1: "Open it" "/usr/lib/not/c/ReactOS" "" "Registry" "\*.reg" "All" "\*.\*"$'
need '^rulsw: app> ntcdlg: 3 result Z:\\var\\lib\\not\\machine.reg$'
needlog '^not-ppm: file dialog save flags 4 filter 1: "Save it" "/usr/lib/not/c/ReactOS" "new" "Registry" "\*.reg" "All" "\*.\*"$'
need '^rulsw: app> ntcdlg: 4 result Z:\\tmp\\fresh.reg$'
needlog '^not-ppm: file dialog folder flags 2 filter 0: "A folder" "/usr/lib/not/c/ReactOS" ""$'
need '^rulsw: app> ntcdlg: 5 result C:\\ReactOS\\system32$'
needlog '^not-ppm: file dialog colour flags 0 filter 0: "" "#102030"$'
need '^rulsw: app> ntcdlg: 6 colour 336699$'
needlog '^not-ppm: file dialog message flags 35 filter 0: "Box" "Save the changes?"$'
need '^rulsw: app> ntcdlg: 7 button 7$'
need '^rulsw: app> ntcdlg: 8 button 2$'
need '^rulsw: app> ntcdlg: done$'
if ((fail)); then grep -a 'hard error\|not implemented\|LDR' "$w/out" | head -10; echo "cdlg-check: FAILED"; exit 1; fi
echo "cdlg-check: PASS"
