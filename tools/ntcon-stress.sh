#!/usr/bin/env bash
# NOT's console under repetition (ticket 0127): user/ntcon.c run N times in one VM on ptyrun's terminal, as
# rulswtest runs it once; a run not done after 30 s has NOT's waiting calls and consoles dumped (SIGUSR2) into
# its log, kept (STRESS_LOG=FILE). Says each run's status and how many stalled.
#   tools/ntcon-stress.sh KERNEL BUSYBOX [N]       (N default 15)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
. "$here/ros-default.sh"   # (ROS_SYSTEM32, ROS_PATCHED: the one-commit tree by default, 0149)
n=${3:-15}
w=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-ntcon.XXXXXX")
trap 'rm -rf -- "$w"' EXIT
${PECC:-x86_64-w64-mingw32-gcc} -O2 -Wall -o "$w/ntcon.exe" "$here/../user/ntcon.c" -lkernel32 || exit 1
${CC:-gcc} -O2 -static -o "$w/ptyrun" "$here/ptyrun.c" || exit 1
printf 'wait ready for keys\nsend x\nsend \\e[A\nsend \\eOP\nwait line: \nsend abd\\x7fc\\r\nwait ctrl-c now\nsleep 200\nsend \\x03\nwait done\nsleep 300\nsend \\x03\n' > "$w/con.in"
cat > "$w/loop.sh" <<L
cp /tmp/ntcon.exe /tmp/con.in .; chmod +x /tmp/ptyrun
for i in \$(seq $n); do
  (sleep 30; kill -USR2 \$(pidof not) 2>/dev/null; echo "rulsw: app stress \$i: dumped") & dw=\$!
  PTYRUN_WAIT_MS=25000 timeout 60 /tmp/ptyrun /tmp/con.raw con.in 45 ntcon.exe ntcon.out 2> /tmp/pty.err
  echo "rulsw: app stress \$i: status \$? \$(grep -c . ntcon.out) lines"
  kill \$dw 2>/dev/null
done
L
flock /tmp/rainyday-vm.lock nice -n 10 env ROS_SYSTEM32="${ROS_SYSTEM32:-/scratch/rainyday/ros-iso/system32}" \
  APPSECS=5 APPEXTRA=$((n * 70)) APP='hostname.exe' APPLOG="$w/log" \
  APPFILES="ntcon.exe=$w/ntcon.exe ptyrun=$w/ptyrun con.in=$w/con.in loop.sh=$w/loop.sh" APPPRE='sh /tmp/loop.sh' \
  "$here/rulswtest.sh" "$1" "$2" > "$w/out" 2>&1
[[ -n ${STRESS_LOG:-} ]] && cp "$w/log" "$STRESS_LOG"
grep -a 'rulsw: app stress' "$w/out"
grep -a '^not: dump' "$w/log" | head -60
bad=$(grep -a 'rulsw: app stress .*: status' "$w/out" | grep -vc 'status 58 ')
echo "ntcon-stress: $bad of $n stalled or failed"
[[ $bad == 0 ]]
