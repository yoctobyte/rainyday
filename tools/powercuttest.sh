#!/usr/bin/env bash
# Power cuts on ext4 (user/powercuttest). The guest writes files, fsync'ing
# each with its directory and saying so, while other files churn unsynced;
# the host cuts the power (QEMU quits) after a number of synced files. Then:
# the disk must say "not clean" (so a boot's e2fsck -p looks), e2fsck -fy
# repairs it, e2fsck -fn finds it clean, and every file said synced, of every
# round, reads back whole. Every other round one clean mount and unmount
# comes between the cut and e2fsck: the disk must stay "not clean".
# Also: a read-only mount, remount,rw and remount,ro (EBUSY with a file open
# for writing); and a disk whose journal needs replaying: read-only, remount
# rw EROFS, the image unchanged.
#   tools/powercuttest.sh KERNEL.elf  (ROUNDS=6; needs mke2fs, e2fsck,
#   dumpe2fs, debugfs, python3)
# Prints "powercuttest: ok" when all passed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
export PATH=$PATH:/sbin:/usr/sbin
for t in mke2fs e2fsck dumpe2fs debugfs python3; do
  command -v $t >/dev/null || { echo "powercuttest: no $t"; exit 1; }
done
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-powercut.XXXXXX")
fails=0 rounds=${ROUNDS:-6}
fail() { echo "powercuttest: FAIL $*"; fails=$((fails + 1)); }
state() { dumpe2fs -h "$1" 2>/dev/null | sed -n 's/^Filesystem state: *//p'; }

# one boot of the guest in PHASE $2 on image $1; with $3 (a count): the
# power cut after that many synced files
boot() {
  local img=$1 phase=$2 cut=${3:-}
  rm -rf "$work/u"; mkdir -p "$work/u"
  local mon=$work/u/mon.sock
  WORK=$work/u KEEP=1 TIMEOUT=${TIMEOUT:-600} UNITENV="PHASE=$phase" \
    QEMU_EXTRA="${QEMU_EXTRA:-} -drive file=$img,format=raw,if=virtio -monitor unix:$mon,server=on,wait=off" \
    "$here/units.sh" "$kernel" powercuttest > "$work/u.log" 2>&1 &
  local pid=$!
  if [[ -n $cut ]]; then
    python3 - "$work/u/console" "$mon" "$cut" "$pid" <<'EOF'
import os, socket, sys, time
con, mon, want, pid = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
t0 = time.time()
while time.time() - t0 < 500:
    try:
        n = open(con, 'rb').read().count(b'powercut: synced ')
    except OSError:
        n = 0
    if n >= want:
        s = socket.socket(socket.AF_UNIX); s.connect(mon); s.sendall(b'quit\n'); time.sleep(1); s.close()
        sys.exit(0)
    try:
        os.kill(pid, 0)
    except OSError:
        sys.exit(1)
    time.sleep(0.2)
sys.exit(1)
EOF
    [[ $? == 0 ]] || fail "$phase: no power cut made (the guest: $(grep -a 'powercuttest:' "$work/u/console" | tail -2 | tr '\n' ' '))"
  fi
  wait $pid
  local r=$?
  tr -d '\r' < "$work/u/console" > "$work/u/con.txt" 2>/dev/null
  grep -a '^powercuttest: FAIL' "$work/u/con.txt"
  grep -a 'panic\|trap:' "$work/u/con.txt" | head -3
  if [[ -z $cut ]]; then
    grep -aq '^powercuttest: ok' "$work/u/con.txt" && [[ $r == 0 ]] || fail "$phase: the guest (units.sh $r)"
  fi
  grep -a '^powercut: synced ' "$work/u/con.txt" | awk '{print $3, $4}' >> "$work/synced"
  grep -a 'e2fsck is recommended\|stays read-only\|read-only (' "$work/u/con.txt" | sed 's/^/powercuttest:   kernel: /' | head -3
}

# every file said synced: there, its size and bytes right
verify() {
  local img=$1 bad=0 n=0
  mkdir -p "$work/out"
  sort -un "$work/synced" > "$work/synced.u"
  : > "$work/dump.cmds"
  while read -r k size; do echo "dump /kept/f.$k $work/out/f.$k" >> "$work/dump.cmds"; done < "$work/synced.u"
  debugfs -f "$work/dump.cmds" "$img" > /dev/null 2>&1
  python3 - "$work/synced.u" "$work/out" <<'EOF' || bad=1
import sys, os
bad = 0; n = 0
for line in open(sys.argv[1]):
    k, size = map(int, line.split()); n += 1
    p = os.path.join(sys.argv[2], 'f.%d' % k)
    try:
        d = open(p, 'rb').read()
    except OSError:
        print('powercuttest: FAIL kept/f.%d (synced) is gone' % k); bad += 1; continue
    want = bytes(((k * 131 + i * 7 + (i >> 12) * 29) & 255) for i in range(size))
    if d != want:
        at = next((i for i in range(min(len(d), size)) if d[i] != want[i]), min(len(d), size))
        print('powercuttest: FAIL kept/f.%d (synced): %d bytes, %d wanted, first wrong at %d' % (k, len(d), size, at)); bad += 1
print('powercuttest:   %d synced files read back, %d wrong' % (n, bad))
sys.exit(bad != 0)
EOF
  [[ $bad == 0 ]] || fails=$((fails + 1))
  rm -rf "$work/out"
}

img=$work/cut.img
truncate -s 512M "$img"
mke2fs -q -F -t ext4 "$img" || { echo "powercuttest: FAIL mke2fs"; exit 1; }
: > "$work/synced"
for ((i = 1; i <= rounds; i++)); do
  cut=$((15 + RANDOM % 40))
  boot "$img" write $cut
  s=$(state "$img")
  [[ $s == "not clean" ]] || fail "round $i: after the cut the state is '$s', not 'not clean'"
  if ((i % 2 == 0)); then
    boot "$img" clean
    s=$(state "$img")
    [[ $s == "not clean" ]] || fail "round $i: a clean unmount of a disk not checked made it '$s'"
  fi
  cp --sparse=always "$img" "$work/preen.img"
  e2fsck -p "$work/preen.img" > "$work/preen.log" 2>&1; p=$?
  rm -f "$work/preen.img"
  e2fsck -fy "$img" > "$work/fsck.log" 2>&1; y=$?
  e2fsck -fn "$img" > "$work/fsck2.log" 2>&1 || { fail "round $i: still damaged after e2fsck -fy:"; grep -v '^Pass\|^e2fsck' "$work/fsck2.log" | head -8; }
  echo "powercuttest: round $i: cut after $cut synced; e2fsck -p exit $p, -fy exit $y: $(grep -v '^Pass\|^e2fsck\|^$' "$work/fsck.log" | grep -v 'files.*blocks' | head -3 | tr '\n' ';' | cut -c1-160)"
  verify "$img"
done
s=$(state "$img")
[[ $s == clean ]] || fail "after e2fsck the state is '$s'"

r=$work/remount.img
truncate -s 64M "$r"; mke2fs -q -F -t ext4 "$r"
boot "$r" remount
[[ $(state "$r") == clean ]] || fail "remount: the state after is '$(state "$r")', not clean"
e2fsck -fn "$r" > "$work/r.log" 2>&1 || fail "remount: e2fsck -fn: $(grep -v '^Pass' "$work/r.log" | head -3 | tr '\n' ';')"
debugfs -R "cat /a" "$r" 2>/dev/null | grep -q hello || fail "remount: /a does not hold what was written"

j=$work/journal.img
truncate -s 64M "$j"; mke2fs -q -F -t ext4 "$j"
debugfs -w -R "feature needs_recovery" "$j" > /dev/null 2>&1
sum=$(md5sum < "$j")
boot "$j" journal
[[ $(md5sum < "$j") == "$sum" ]] || fail "journal: the image changed (a write next to a journal to replay)"

if [[ $fails == 0 ]]; then echo "powercuttest: ok ($rounds cuts)"; chmod -R u+rwX "$work"; rm -rf -- "${work:?}"
else echo "powercuttest: FAIL ($fails; the work dir kept: $work)"; exit 1; fi
