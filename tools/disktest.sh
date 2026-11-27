#!/usr/bin/env bash
# Rainyday ext2/ext4 check: build an image with known contents, boot Rainyday
# with it as a disk (virtio, or SATA: DISK=ahci) running tests/disk.sh, then check the image on
# the host (e2fsck, and debugfs for what the guest wrote).
#   tools/disktest.sh KERNEL.elf BUSYBOX [BLOCKSIZE]
# MEMTEST=path/to/memtest also runs it on the mounted disk; so does each of
# UNITS="built/inotest built/systest ..." (test programs that take a directory).
# FUSE=1 mounts it through Alpine's fuse2fs (a process; ticket 0057).
# FSTYPE=ext4 (or ext3) makes the image with mke2fs's defaults for it
# (ext4: extents, 64-bit descriptors, flex_bg, metadata checksums, a hashed
# directory index); the default is ext2 without the index.
# DISK=ahci attaches it as a SATA disk (sda) on an AHCI controller instead;
# DISK=virtio1 as a virtio disk that has only the 1.x interface;
# DISK=nvme as an NVMe namespace (nvme0n1);
# QEMU_EXTRA: more QEMU options.
# MACHINE=q35 uses that machine (and with DISK=ahci, its built-in ICH9 one).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 bs=${3:-1024}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-disk.XXXXXX")
# the work dir (a disk image of hundreds of MB) goes when the run ends;
# KEEP=1 keeps it, to look at afterwards
[[ ${KEEP:-} == 1 ]] || trap 'rm -rf -- "$work"' EXIT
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
# an extended attribute made on the host (mke2fs -d copies it): user/xattrtest.c reads it
echo x > "$work/tree/xattr.host"
python3 -c 'import os,sys; os.setxattr(sys.argv[1], "user.host", b"made on the host")' "$work/tree/xattr.host" 2> /dev/null
fstype=${FSTYPE:-ext2}
opts=()
[[ $fstype == ext2 ]] && opts=(-O ^dir_index)
mke2fs -q -t "$fstype" -b "$bs" "${opts[@]}" -d "$work/tree" "$work/disk.img" 32M
[[ $fstype == ext2 ]] || e2fsck -fyD "$work/disk.img" > /dev/null 2>&1   # index the big directory
echo "$fstype" > "$work/fstype"
drive=(-drive file="$work/disk.img",format=raw,if=virtio)
echo vda > "$work/diskdev"
if [[ ${DISK:-} == virtio1 ]]; then   # a virtio 1.x device with no legacy interface
  drive=(-drive file="$work/disk.img",format=raw,if=none,id=d0 -device virtio-blk-pci,drive=d0,disable-legacy=on)
fi
if [[ ${DISK:-} == nvme ]]; then
  echo nvme0n1 > "$work/diskdev"
  drive=(-drive file="$work/disk.img",format=raw,if=none,id=d0 -device nvme,drive=d0,serial=rainyday0)
fi
if [[ ${DISK:-} == ahci ]]; then
  echo sda > "$work/diskdev"
  if [[ ${MACHINE:-} == q35 ]]; then
    drive=(-drive file="$work/disk.img",format=raw,if=none,id=d0 -device ide-hd,drive=d0,bus=ide.0)
  else
    drive=(-drive file="$work/disk.img",format=raw,if=none,id=d0 -device ahci,id=sata -device ide-hd,drive=d0,bus=sata.0)
  fi
fi
machine=()
[[ -n ${MACHINE:-} ]] && machine=(-machine "$MACHINE")
# the sparse files tests/disk.sh writes, made here the same way
for i in $(seq 0 399); do printf "%04d" "$i" | dd of="$work/sparse" bs=1024 seek=$((i * 2)) conv=notrunc 2> /dev/null; done
for i in $(seq 399 -1 0); do printf "%04d" "$i" | dd of="$work/sparse2" bs=1024 seek=$((i * 3)) conv=notrunc 2> /dev/null; done
truncate -s $((401 * 1024)) "$work/sparse"
extra=("etc/fstype=$work/fstype" "etc/diskdev=$work/diskdev")
[[ -n ${MEMTEST:-} ]] && extra+=("bin/memtest=$MEMTEST")     # a built user/memtest.c
for u in ${UNITS:-}; do extra+=("units/$(basename "$u")=$u"); done
# FUSE=1: mount through Alpine's fuse2fs (tools/fuse-alpine.sh fetches it)
# instead of the kernel's ext2: it, its libraries and musl's loader go in
if [[ ${FUSE:-} == 1 ]]; then
  echo fuse2fs > "$work/fstype"
  fr=$work/fuseroot
  mkdir -p "$fr"
  for p in fuse2fs-1.47.4-r0 fuse3-libs-3.18.3-r0 e2fsprogs-libs-1.47.4-r0 libblkid-2.42.3-r1 \
           libcom_err-1.47.4-r0 libuuid-2.42.3-r1 libeconf-0.8.3-r0; do
    a=${PAYLOAD:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/alpine-fuse}/$p.apk
    [[ -s $a ]] || { echo "disktest: no $a (run tools/fuse-alpine.sh once)"; exit 1; }
    tar -xzf "$a" -C "$fr" --exclude='.PKGINFO' --exclude='.SIGN*' 2> /dev/null
  done
  musl=${USERLAND:-$HOME/.cache/rainyday-live-userland}/lib/ld-musl-x86_64.so.1
  extra+=("bin/fuse2fs=$fr/usr/bin/fuse2fs" "lib/ld-musl-x86_64.so.1=$musl")
  for l in "$fr"/usr/lib/*.so.*; do       # (each by its own name; links resolved)
    extra+=("usr/lib/$(basename "$l")=$(realpath "$l")")
  done
fi
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$here/../tests/disk.sh" "${extra[@]}" > /dev/null
accel=()
[[ -r /dev/kvm && -w /dev/kvm ]] && accel=(-enable-kvm -cpu host)
timeout 180 nice qemu-system-x86_64 "${accel[@]}" "${machine[@]}" -kernel "$kernel" -m "${MEM:-1G}" ${QEMU_EXTRA:-} -serial stdio \
  -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  "${drive[@]}" -initrd "$work/root.cpio" \
  < /dev/null > "$work/console" 2>&1
echo "qemu status $?"
tr -d '\r' < "$work/console" | sed -n '/starting/,$p'
echo "--- expected sha256 prefix of big.bin: $want"
echo "--- e2fsck -fn:"
e2fsck -fn "$work/disk.img" 2>&1 | grep -v "^e2fsck "
for f in sparse sparse2; do
  debugfs -R "dump /$f $work/$f.guest" "$work/disk.img" 2> /dev/null
  if cmp -s "$work/$f" "$work/$f.guest"; then echo "$f: same as the host's"; else echo "$f: DIFFERS"; fi
done
echo "--- debugfs:"
debugfs -R "cat /new.txt" "$work/disk.img" 2>/dev/null
debugfs -R "cat /memtest.keep" "$work/disk.img" 2>/dev/null
debugfs -R "ls -l /newdir" "$work/disk.img" 2>/dev/null | head -5
if debugfs -R "stat /xattr.keep" "$work/disk.img" 2> /dev/null | grep -q Inode; then   # (written by xattrtest)
  echo "--- xattrs:"
  debugfs -R "ea_list /xattr.keep" "$work/disk.img" 2> /dev/null | tr -s ' ' | cut -c1-80
fi
if debugfs -R "stat /acl.dir" "$work/disk.img" 2> /dev/null | grep -q Inode; then   # (written by acltest)
  echo "--- ACLs:"
  for f in /acl.dir /acl.dir/file /acl.dir/sub; do
    debugfs -R "ea_list $f" "$work/disk.img" 2> /dev/null | tr -s ' ' | cut -c1-100
  done
  if sudo -n true 2> /dev/null; then    # as Linux reads them
    mkdir -p "$work/mnt"
    if sudo -n mount -o loop,ro "$work/disk.img" "$work/mnt"; then
      getfacl -n "$work/mnt/acl.dir" "$work/mnt/acl.dir/file" 2> /dev/null | grep -v '^#' | tr '\n' ' '
      echo
      sudo -n umount "$work/mnt"
    fi
  fi
fi
if [[ ${KEEP:-} == 1 ]]; then echo "work dir $work (kept)"; fi
