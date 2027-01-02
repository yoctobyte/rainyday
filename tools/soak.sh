#!/usr/bin/env bash
# user/soaktest.c for a long time: files on an ext4 disk, more memory than the
# machine has (a swap disk), processes, TCP and threads at once; after it the
# disk checked by e2fsck, and the console for what the kernel complained of.
#   ARCH=aarch64 tools/soak.sh KERNEL [SECONDS]     (default 600; ARCH as in units.sh)
# QEMU_EXTRA="-smp 4", QEMU_CPU, MACHINE   as units.sh's; MEM=256M the machine's RAM
# APPEND="..."   more on the kernel's command line (soakseed=N: the same numbers again)
# TESTS="..."    other tests in the same start, before it (swapstresstest, memcgstresstest...)
# OUT=DIR        the console and, if it fails, the disk are left there
# "soak: ok" last, else what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: soak.sh KERNEL [SECONDS]}; secs=${2:-600}
arch=${ARCH:-x86_64}; out=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/rainyday-soak.XXXXXX")}
mkdir -p "$out"; PATH=$PATH:/sbin:/usr/sbin
rm -f "$out/fs.img" "$out/swap.img"
mke2fs -q -F -t ext4 -b 4096 -L soakfs "$out/fs.img" 512M || exit 1
truncate -s 768M "$out/swap.img" && chmod 600 "$out/swap.img" && mkswap -q -L soakswap "$out/swap.img" || exit 1
drives="-drive file=$out/fs.img,format=raw,if=none,id=sk0 -drive file=$out/swap.img,format=raw,if=none,id=sk1"
case $arch in
  s390x) drives+=" -device virtio-blk-ccw,drive=sk0 -device virtio-blk-ccw,drive=sk1" ;;
  armv6) drives="-drive file=$out/fs.img,format=raw,if=sd" ;;      # (one card: no swap)
  *) drives+=" -device virtio-blk-pci,drive=sk0 -device virtio-blk-pci,drive=sk1" ;;
esac
export mem=${MEM:-256M}
# shellcheck disable=SC2086
KEEP=1 WORK=$out/w ARCH=$arch QEMU_EXTRA="${QEMU_EXTRA:-} $drives" TIMEOUT=${TIMEOUT:-$((secs * 2 + 1500))} \
  APPEND="kmalloc.poison=1 uaccess.strict=1 soak=$secs soakdisks=$([[ $arch == armv6 ]] && echo 1 || echo 2) ${APPEND:-}" bash -c 'mkdir -p "$WORK" && "$@"' - "$here/units.sh" "$kernel" ${TESTS:-} soaktest > "$out/units" 2>&1
bad=$?
con=$out/w/console
grep -aE '^soaktest:|^units:|stresstest: (FAIL|ok)' "$con" "$out/units" -h | awk '!/ s: files/ { print; next } { last = $0 } END { print last }'
# (a worker killed for want of memory is a fault too: there is swap enough)
if grep -aE 'panic|unhandled|outside uaccess|out of memory|corrupt|BUG|stall|ext4:.*(error|bad)|I/O error' "$con" | grep -avE '^[a-z0-9_]+test:' | head -20 | grep .; then bad=1; fi
e2fsck -fn "$out/fs.img" > "$out/fsck" 2>&1 || { echo "soak: e2fsck finds faults:"; head -20 "$out/fsck"; bad=1; }
rm -f "$out/swap.img" "$out"/w/u.cpio; [[ $bad == 0 ]] && rm -f "$out/fs.img"
[[ $bad == 0 ]] && echo "soak: ok" || echo "soak: FAILED ($out)"
exit $((bad != 0))
