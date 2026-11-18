#!/usr/bin/env bash
# Rainyday root on disk: an ext2 image holding a busybox system with
# tests/root.sh as /sbin/init, booted twice: with root=/dev/vda and no
# initramfs, then from an initramfs that switch_roots to it. The host then
# checks the image (e2fsck) and reads what the guest wrote (debugfs).
#   tools/roottest.sh KERNEL.elf BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-root.XXXXXX")
# the work dir (a disk image of hundreds of MB) goes when the run ends;
# KEEP=1 keeps it, to look at afterwards
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
tree=$work/tree
mkdir -p "$tree/bin" "$tree/sbin" "$tree/etc" "$tree/dev" "$tree/proc" "$tree/tmp" "$tree/root"
cp "$bb" "$tree/bin/busybox"
for a in $("$bb" --list); do
  [[ $a == busybox ]] || ln -s busybox "$tree/bin/$a"
done
printf 'root:x:0:0:root:/root:/bin/sh\n' > "$tree/etc/passwd"
printf 'root:x:0:\n' > "$tree/etc/group"
echo "a file the host put in /tmp" > "$tree/tmp/from-host"
install -m 755 "$here/../tests/root.sh" "$tree/sbin/init"
size=$(( $(du -sm "$tree" | cut -f1) + 64 ))
fstype=${FSTYPE:-ext2}                 # or ext4: mke2fs's defaults for it
opts=()
[[ $fstype == ext2 ]] && opts=(-O ^dir_index)
mke2fs -q -t "$fstype" "${opts[@]}" -d "$tree" "$work/disk.img" "${size}M"
"$here/mkroot-busybox.sh" "$work/initrd.cpio" "$bb" "$here/../tests/switchroot.sh" > /dev/null
accel=()
[[ -r /dev/kvm && -w /dev/kvm ]] && accel=(-enable-kvm -cpu host)
boot() {
  timeout 180 nice qemu-system-x86_64 "${accel[@]}" -kernel "$kernel" -m "${MEM:-1G}" -serial stdio \
    -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    -drive file="$work/disk.img",format=raw,if=virtio "$@" < /dev/null 2>&1 | tr -d '\r'
  echo "qemu status ${PIPESTATUS[0]}"
}
echo "=== root=/dev/vda"
boot -append "root=/dev/vda" | sed -n '/root is/,$p'
echo "=== initramfs, switch_root"
boot -initrd "$work/initrd.cpio" | sed -n '/starting/,$p'
echo "--- e2fsck -fn:"
e2fsck -fn "$work/disk.img" 2>&1 | tail -3
echo "--- debugfs:"
debugfs -R "cat /root-written.txt" "$work/disk.img" 2>/dev/null
if [[ ${KEEP:-} == 1 ]]; then echo "work dir $work (kept)"; fi
