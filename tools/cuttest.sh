#!/usr/bin/env bash
# Rainyday: power cuts in the middle of discard and swap-file writes (ext4,
# no journal: we write in place). One 96 MiB ext4 image, ROUNDS boots of
# user/cutchurntest (through tools/units.sh) each killed at a random second
# (QEMU killed: whatever the guest had not written is lost, as at a power
# cut). After each: e2fsck -fn may find what a cut leaves without a
# journal (counts and bitmaps, orphans, sizes; shown), never a block
# claimed by two files; every keep file the guest said it had
# fsynced must be there, byte for byte (debugfs); then e2fsck -fy and the
# next round, which reads every keep file back from inside too.
#   tools/cuttest.sh KERNEL.elf
# ROUNDS=N (default 6), SEED=N, CUT_MIN/CUT_MAX seconds after the boot
# starts (default 18, 40), QEMU_EXTRA=... as units.sh's ("-smp 4").
# Needs mke2fs, e2fsck, debugfs, python3. Prints "cuttest: ok" when all passed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
rounds=${ROUNDS:-6}
RANDOM=${SEED:-1}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-cut.XXXXXX")
img=$work/cut.img
truncate -s 96M "$img"
mke2fs -q -F -t ext4 -O ^has_journal -E nodiscard "$img" || { echo "cuttest: no mke2fs"; exit 1; }
fails=0
kept=$work/kept.txt
: > "$kept"
for ((r = 1; r <= rounds; r++)); do
  cut=$(( ${CUT_MIN:-18} + RANDOM % (${CUT_MAX:-40} - ${CUT_MIN:-18} + 1) ))
  rm -rf "$work/u"; mkdir -p "$work/u"
  WORK=$work/u KEEP=1 TIMEOUT=$cut QEMU_EXTRA="${QEMU_EXTRA:-} -drive file=$img,format=raw,if=virtio,discard=unmap" \
    "$here/units.sh" "$kernel" cutchurntest > "$work/u.log" 2>&1
  con=$work/u/console
  cp "$con" "$work/console-$r" 2>/dev/null     # (each round's, for a FAIL's look back)
  tr -d '\r' < "$con" | grep -a '^cutchurntest: kept ' | awk '{print $3, $4, "keep"}' >> "$kept"
  tr -d '\r' < "$con" | grep -a '^cutchurntest: shrinkable ' | awk '{print $3, $4, "shr"}' >> "$kept"
  tr -d '\r' < "$con" | grep -a '^cutchurntest: cutting ' | awk '{print $3, $4, $5}' >> "$work/cuts.txt"
  n=$(tr -d '\r' < "$con" | grep -ac '^cutchurntest: kept ')
  echo "cuttest: round $r cut at ${cut}s: $n keep files fsynced; $(tr -d '\r' < "$con" | grep -a 'keep files read back\|no swap file\|swap file on it' | sed 's/^cutchurntest: //' | tr '\n' ' ')"
  if tr -d '\r' < "$con" | grep -aq 'FAIL\|panic\|trap'; then
    echo "cuttest: FAIL round $r, from the guest:"; tr -d '\r' < "$con" | grep -a 'FAIL\|panic\|trap' | head -5
    fails=$((fails + 1))
  fi
  c1=$(tr -d '\r' < "$con" | grep -ac "round $r checked"); c2=$(tr -d '\r' < "$con" | grep -ac "checks of round $r done")
  [ "$c1" = 0 ] && [ "$c2" != 0 ] && echo "cuttest: (round $r: its 'checked' line broken, the second one seen)"
  if [ "$c1" = 0 ] && [ "$c2" = 0 ]; then
    echo "cuttest: FAIL round $r: the guest never got as far as its checks (cut at ${cut}s); its console's last lines:"
    tr -d '\r' < "$con" | tail -6 | sed 's/^/cuttest:   /'
    echo "cuttest:   (its lines naming a round:)"; tr -d '\r' < "$con" | grep -a 'round' | head -4 | cat -v | sed 's/^/cuttest:   /'
    fails=$((fails + 1))
  fi
  e2fsck -fn "$img" > "$work/fsck.txt" 2>&1
  # what a cut may leave, and what it must never
  # (no journal: a cut may leave counts, bitmaps, orphans, sizes and entries
  # to inodes never written; never one block in two files)
  if grep -qiE 'multiply-claimed|shared with [0-9]+ file' "$work/fsck.txt"; then
    echo "cuttest: FAIL round $r: e2fsck found blocks claimed twice:"
    grep -iE 'multiply-claimed|shared with' "$work/fsck.txt" | head -8
    fails=$((fails + 1))
  fi
  echo "cuttest:   e2fsck -fn: $(grep -cE '^(Block bitmap|Free blocks|Free inodes|Inode bitmap)' "$work/fsck.txt") count/bitmap lines; $(grep -ciE 'orphan|unattached|deleted' "$work/fsck.txt") orphan/unattached; $(grep -ciE 'i_size|i_blocks' "$work/fsck.txt") size; other: $(grep -vE '^(Pass|Block bitmap|Free blocks|Free inodes|Inode bitmap|Fix|Padding|Directories count|e2fsck|/|$| )' "$work/fsck.txt" | grep -viE 'orphan|unattached|deleted|i_size|i_blocks|differences|count wrong' | head -3 | tr '\n' '|')"
  cp "$work/fsck.txt" "$work/fsck-$r.txt"
  e2fsck -fy "$img" > "$work/fsck2.txt" 2>&1
  cp "$work/fsck2.txt" "$work/fsck2-$r.txt"     # (each round's repairs kept: what a FAIL's file went through)
  e2fsck -fn "$img" > "$work/fsck3.txt" 2>&1 || { echo "cuttest: FAIL round $r: still not clean after e2fsck -fy"; tail -5 "$work/fsck3.txt"; fails=$((fails + 1)); }
  # every keep file fsynced so far: there, byte for byte
  touch "$work/cuts.txt"
  python3 - "$img" "$kept" "$work/cuts.txt" > "$work/check.txt" <<'EOF' || fails=$((fails + 1))
import subprocess, sys
img, kept = sys.argv[1], sys.argv[2]
def size(r, n): return 4096 * (1 + (n * 7 + r) % 37) + (n * 13 + r) % 123
def body(r, n):
    return bytes((r * 131 + n * 7 + i + (i >> 12) * 29) & 0xff for i in range(size(r, n)))
bad = 0; pairs = [l.split() for l in open(kept) if l.strip()]
cuts = {}                               # (r, n): the smallest length a shrink was told to cut it to
for l in open(sys.argv[3]):
    f = l.split()
    if len(f) == 3:
        k = (int(f[0]), int(f[1])); cuts[k] = min(cuts.get(k, 1 << 40), int(f[2]))
shr = 0
for r, n, kind in pairs:
    r, n = int(r), int(n)
    name = "/%s-%d-%d" % (kind, r, n)
    st = subprocess.run(["debugfs", "-R", "stat " + name, img], capture_output=True, text=True).stdout
    got = subprocess.run(["debugfs", "-R", "cat " + name, img], capture_output=True).stdout
    want = body(r, n)
    if kind == "shr":
        shr += 1
        c = cuts.get((r, n))
        # (a cut caught halfway: the old size over the new end's zeros, bytes
        # asked away; the block with the new end may be its old self or zeroed)
        ok = "Inode:" in st and len(got) <= len(want) and (got == want[:len(got)] or (
             c is not None and got[:c] == want[:c] and all(g == 0 or g == w for g, w in zip(got[c:], want[c:]))))
    else:
        ok = got == want
    if not ok:
        bad += 1
        if bad <= 5:
            z = sum(1 for i in range(min(len(got), len(want))) if got[i] != want[i])
            print("cuttest: FAIL %s: %s" % (name, "missing" if "Inode:" not in st else
                  "%d bytes (of %d), %d of them wrong%s" % (len(got), len(want), z, ", zeros" if z and got.count(0) >= z else "")))
print("cuttest:   %d files checked from the host (%d of them cut short after their fsync), %d wrong" % (len(pairs), shr, bad))
sys.exit(1 if bad else 0)
EOF
  cat "$work/check.txt"
  # a wrong file: its extents and what e2fsck said of its inode, every round so far
  for f in $(grep -ao 'FAIL /[a-z]*-[0-9]*-[0-9]*' "$work/check.txt" | awk '{print $2}' | sort -u | head -3); do
    ino=$(debugfs -R "stat $f" "$img" 2>/dev/null | grep -ao 'Inode: [0-9]*' | awk '{print $2}')
    echo "cuttest: (the FAIL $f, inode $ino: its extents)"; debugfs -R "ex $f" "$img" 2>/dev/null | head -24 | sed 's/^/cuttest:   /'
    for x in "$work"/fsck-*.txt "$work"/fsck2-*.txt; do
      grep -aiE "inode $ino([^0-9]|\$)" "$x" | head -4 | sed "s|^|cuttest:   $(basename "$x"): |"
    done
  done
done
total=$(wc -l < "$kept")
[[ $total -gt 0 ]] || { echo "cuttest: FAIL no keep file was ever fsynced"; fails=$((fails + 1)); }
if [[ $fails == 0 ]]; then echo "cuttest: ok ($rounds cuts, $total keep files)"; chmod -R u+rwX "$work"; rm -rf -- "${work:?}"
else echo "cuttest: FAIL ($fails; the work dir kept: $work)"; exit 1; fi
