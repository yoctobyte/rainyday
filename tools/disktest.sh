#!/usr/bin/env bash
# Gibux ext2 check: build an ext2 image with known contents, boot Gibux
# with it as a virtio disk running tests/disk.sh, then check the image on
# the host (e2fsck, and debugfs for what the guest wrote).
#   tools/disktest.sh KERNEL.elf BUSYBOX [BLOCKSIZE]
# MEMTEST=path/to/memtest also runs it on the mounted disk.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 bs=${3:-1024}
work=$(mktemp -d "${TMPDIR:-/tmp}/gibux-disk.XXXXXX")
mkdir -p "$work/tree/sub"
echo "hello from the host" > "$work/tree/hello.txt"
head -c 5000000 /dev/urandom > "$work/tree/big.bin"
echo a > "$work/tree/sub/a.txt"
echo b > "$work/tree/sub/b.txt"
echo bye > "$work/tree/remove-me.txt"
ln -s hello.txt "$work/tree/link"
want=$(sha256sum < "$work/tree/big.bin" | cut -c1-16)
mke2fs -q -t ext2 -b "$bs" -O ^dir_index -d "$work/tree" "$work/disk.img" 32M
extra=()
[[ -n ${MEMTEST:-} ]] && extra=("bin/memtest=$MEMTEST")     # a built user/memtest.c
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$here/../tests/disk.sh" "${extra[@]}" > /dev/null
accel=()
[[ -r /dev/kvm && -w /dev/kvm ]] && accel=(-enable-kvm -cpu host)
timeout 180 nice qemu-system-x86_64 "${accel[@]}" -kernel "$kernel" -m "${MEM:-1G}" -serial stdio \
  -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -drive file="$work/disk.img",format=raw,if=virtio -initrd "$work/root.cpio" \
  < /dev/null > "$work/console" 2>&1
echo "qemu status $?"
tr -d '\r' < "$work/console" | sed -n '/starting/,$p'
echo "--- expected sha256 prefix of big.bin: $want"
echo "--- e2fsck -fn:"
e2fsck -fn "$work/disk.img" 2>&1 | tail -4
echo "--- debugfs:"
debugfs -R "cat /new.txt" "$work/disk.img" 2>/dev/null
debugfs -R "cat /memtest.keep" "$work/disk.img" 2>/dev/null
debugfs -R "ls -l /newdir" "$work/disk.img" 2>/dev/null | head -5
echo "work dir $work"
