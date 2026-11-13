#!/usr/bin/env bash
# Gibux ext2/ext4 check: build an image with known contents, boot Gibux
# with it as a virtio disk running tests/disk.sh, then check the image on
# the host (e2fsck, and debugfs for what the guest wrote).
#   tools/disktest.sh KERNEL.elf BUSYBOX [BLOCKSIZE]
# MEMTEST=path/to/memtest also runs it on the mounted disk; so does each of
# UNITS="built/inotest built/systest ..." (test programs that take a directory).
# FSTYPE=ext4 (or ext3) makes the image with mke2fs's defaults for it
# (ext4: extents, 64-bit descriptors, flex_bg, metadata checksums, a hashed
# directory index); the default is ext2 without the index.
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
mkdir -p "$work/tree/bigdir"           # big enough for a hashed index (ext3/ext4)
for i in $(seq 1 300); do echo "$i" > "$work/tree/bigdir/file-with-a-longer-name-$i"; done
want=$(sha256sum < "$work/tree/big.bin" | cut -c1-16)
fstype=${FSTYPE:-ext2}
opts=()
[[ $fstype == ext2 ]] && opts=(-O ^dir_index)
mke2fs -q -t "$fstype" -b "$bs" "${opts[@]}" -d "$work/tree" "$work/disk.img" 32M
[[ $fstype == ext2 ]] || e2fsck -fyD "$work/disk.img" > /dev/null 2>&1   # index the big directory
echo "$fstype" > "$work/fstype"
# the sparse files tests/disk.sh writes, made here the same way
for i in $(seq 0 399); do printf "%04d" "$i" | dd of="$work/sparse" bs=1024 seek=$((i * 2)) conv=notrunc 2> /dev/null; done
for i in $(seq 399 -1 0); do printf "%04d" "$i" | dd of="$work/sparse2" bs=1024 seek=$((i * 3)) conv=notrunc 2> /dev/null; done
truncate -s $((401 * 1024)) "$work/sparse"
extra=("etc/fstype=$work/fstype")
[[ -n ${MEMTEST:-} ]] && extra+=("bin/memtest=$MEMTEST")     # a built user/memtest.c
for u in ${UNITS:-}; do extra+=("units/$(basename "$u")=$u"); done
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
for f in sparse sparse2; do
  debugfs -R "dump /$f $work/$f.guest" "$work/disk.img" 2> /dev/null
  if cmp -s "$work/$f" "$work/$f.guest"; then echo "$f: same as the host's"; else echo "$f: DIFFERS"; fi
done
echo "--- debugfs:"
debugfs -R "cat /new.txt" "$work/disk.img" 2>/dev/null
debugfs -R "cat /memtest.keep" "$work/disk.img" 2>/dev/null
debugfs -R "ls -l /newdir" "$work/disk.img" 2>/dev/null | head -5
echo "work dir $work"
