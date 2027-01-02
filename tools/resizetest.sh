#!/usr/bin/env bash
# Online resize (EXT4_IOC_RESIZE_FS: resize2fs, systemd-growfs-root), one boot
# of user/resizefstest per kind of filesystem. Each disk is bigger than its
# filesystem (a sparse file); the guest grows it in steps (resize.cfg) and
# fills the new room; then e2fsck -fn must find it clean, and dumpe2fs the
# size the guest reported.
#   tools/resizetest.sh KERNEL.elf      (needs mke2fs, e2fsck, dumpe2fs)
# Prints "resizetest: ok" when all passed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
export PATH=$PATH:/sbin:/usr/sbin
command -v mke2fs >/dev/null || { echo "resizetest: no mke2fs"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-resize.XXXXXX")
fails=0
# name | disk MiB | mke2fs options | fs size | steps ("BLOCKS ERRNO", ;-separated) | fill MiB (0: till full)
cases=(
  "ext4-1k|400|-t ext4 -b 1024|64M|98304 0;262144 0;131072 22;409600 0|0"
  "ext4-debian|2600|-t ext4 -b 4096 -O metadata_csum_seed,orphan_file -E lazy_itable_init=1|300M|200000 0;655360 0|96"
  "ext4-noresv|300|-t ext4 -b 1024 -O ^resize_inode|64M|131072 0;307200 95|0"
  "ext2-1k|300|-t ext2 -b 1024|32M|65536 0;307200 0|0"
  "ext4-9g|9300|-t ext4 -b 4096|200M|2359296 0|64"
)
for c in "${cases[@]}"; do
  IFS='|' read -r name disk opts fssize steps fill <<< "$c"
  img=$work/$name.img d=$work/$name.d
  mkdir -p "$d"; tr ';' '\n' <<< "$steps" > "$d/resize.cfg"; echo "$fill" > "$d/fill.cfg"
  rm -f "$img"; truncate -s "${disk}M" "$img"
  # shellcheck disable=SC2086
  mke2fs -q -F $opts -d "$d" "$img" "$fssize" || { echo "resizetest: FAIL $name: mke2fs"; fails=$((fails + 1)); continue; }
  rm -rf "$work/u"; mkdir -p "$work/u"
  WORK=$work/u KEEP=1 TIMEOUT=${TIMEOUT:-600} QEMU_EXTRA="${QEMU_EXTRA:-} -drive file=$img,format=raw,if=virtio" \
    "$here/units.sh" "$kernel" resizefstest > "$work/u.log" 2>&1
  r=$?
  con=$(tr -d '\r' < "$work/u/console" 2>/dev/null)
  grep -a '^resizefstest: \(step\|final\|FAIL\)' <<< "$con" | sed "s/^resizefstest:/resizetest: $name:/"
  grep -aq 'resizefstest: ok' <<< "$con" && [[ $r == 0 ]] || { echo "resizetest: FAIL $name: the guest (units.sh $r)"; grep -a 'panic\|trap\|ext[24]:' <<< "$con" | head -5; fails=$((fails + 1)); }
  e2fsck -fn "$img" > "$work/$name.fsck" 2>&1
  if [[ $? != 0 ]]; then
    echo "resizetest: FAIL $name: e2fsck -fn:"; grep -v '^Pass\|^e2fsck' "$work/$name.fsck" | head -12 | sed 's/^/resizetest:   /'
    fails=$((fails + 1))
  fi
  got=$(dumpe2fs -h "$img" 2>/dev/null | awk -F: '/^Block count/ {gsub(/ /, "", $2); print $2}')
  said=$(grep -ao 'resizefstest: final [0-9]*' <<< "$con" | awk '{print $3}')
  [[ -n $said && $got == "$said" ]] || { echo "resizetest: FAIL $name: dumpe2fs says $got blocks, the guest $said"; fails=$((fails + 1)); }
  echo "resizetest: $name: $(tail -1 "$work/$name.fsck")"
  rm -f "$img"
done
if [[ $fails == 0 ]]; then echo "resizetest: ok (${#cases[@]} kinds)"; chmod -R u+rwX "$work"; rm -rf -- "${work:?}"
else echo "resizetest: FAIL ($fails; the work dir kept: $work)"; exit 1; fi
