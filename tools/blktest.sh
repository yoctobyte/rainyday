#!/usr/bin/env bash
# Rainyday block devices: three virtio disks at once, each a different
# layout, every filesystem mounted together (tests/blk.sh), then checked
# on the host (e2fsck, and debugfs for what the guest wrote).
#   vda  ext2 (1 KiB blocks) on the whole disk
#   vdb  MBR: vdb1 ext4, an extended partition with logical vdb5 ext2
#   vdc  GPT: vdc1 ext4, vdc2 ext2
# and a filesystem the guest makes in a file on vda, through a loop device
#   tools/blktest.sh KERNEL.elf BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-blk.XXXXXX")
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
tree() { mkdir -p "$work/t-$1"; echo "on $1" > "$work/t-$1/$1.txt"; }
# a filesystem in a partition: made apart, then put in place
put() {     # put IMAGE START_SECTOR SECTORS TYPE BLOCKSIZE NAME
  tree "$6"
  mke2fs -q -t "$4" -b "$5" -d "$work/t-$6" "$work/$6.fs" "$(( $3 / 2 ))k"
  dd if="$work/$6.fs" of="$1" bs=512 seek="$2" conv=notrunc status=none
}
tree vda
mke2fs -q -t ext2 -b 1024 -O ^dir_index -d "$work/t-vda" "$work/vda.img" 16M
truncate -s 64M "$work/vdb.img"
sfdisk -q "$work/vdb.img" > /dev/null <<'EOF'
label: dos
start=2048, size=49152, type=83
start=53248, size=73728, type=5
start=55296, size=32768, type=83
EOF
put "$work/vdb.img" 2048 49152 ext4 4096 vdb1
put "$work/vdb.img" 55296 32768 ext2 1024 vdb5
truncate -s 40M "$work/vdc.img"
sfdisk -q "$work/vdc.img" > /dev/null <<'EOF'
label: gpt
start=2048, size=32768
start=34816, size=32768
EOF
put "$work/vdc.img" 2048 32768 ext4 4096 vdc1
put "$work/vdc.img" 34816 32768 ext2 1024 vdc2
debugfs -R "bmap /vdc2.txt 0" "$work/vdc2.fs" 2> /dev/null > "$work/vdc2.blk"    # (tests/blk.sh's raw write)
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$here/../tests/blk.sh" "etc/vdc2.blk=$work/vdc2.blk" > /dev/null
accel=()
[[ -r /dev/kvm && -w /dev/kvm ]] && accel=(-enable-kvm -cpu host)
drives=()
for d in vda vdb vdc; do drives+=(-drive "file=$work/$d.img,format=raw,if=virtio"); done
timeout 180 nice qemu-system-x86_64 "${accel[@]}" -kernel "$kernel" -m "${MEM:-1G}" -serial stdio \
  -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  "${drives[@]}" -initrd "$work/root.cpio" < /dev/null > "$work/console" 2>&1
echo "qemu status $?"
tr -d '\r' < "$work/console" | sed -n '/starting/,$p'
# each filesystem, taken out of its disk, as the host sees it
check() {   # check IMAGE START_SECTOR SECTORS NAME
  dd if="$1" of="$work/$4.out" bs=512 skip="$2" count="$3" status=none
  echo "--- $4: e2fsck: $(e2fsck -fn "$work/$4.out" > "$work/$4.fsck" 2>&1 && echo clean || { echo "PROBLEMS"; grep -vE "^Pass|^e2fsck|files \(" "$work/$4.fsck" | head -5; })"
  echo "--- $4: new.txt: $(debugfs -R "cat /new.txt" "$work/$4.out" 2> /dev/null)"
}
check "$work/vda.img" 0 32768 vda
check "$work/vdb.img" 2048 49152 vdb1
check "$work/vdb.img" 55296 32768 vdb5
check "$work/vdc.img" 2048 32768 vdc1
check "$work/vdc.img" 34816 32768 vdc2
# the image the guest made in a file on vda and wrote through a loop device
debugfs -R "dump /img $work/loop.out" "$work/vda.out" 2> /dev/null
echo "--- loop image: e2fsck: $(e2fsck -fn "$work/loop.out" > /dev/null 2>&1 && echo clean || echo PROBLEMS)"
echo "--- loop image: new.txt: $(debugfs -R "cat /new.txt" "$work/loop.out" 2> /dev/null)"
if [[ ${KEEP:-} == 1 ]]; then echo "work dir $work (kept)"; fi
