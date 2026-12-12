#!/usr/bin/env bash
# tools/fuse-alpine.sh KERNEL.elf: filesystems in user space as Alpine ships
# them, unchanged, on Rainyday (ticket 0057): fuse2fs (libfuse3) on an ext4
# image made here, ntfs-3g on an NTFS image, fuse-exfat on an exFAT one
# (ticket 0126: written in the guest, read back after a remount, fsck.exfat
# here after). Through each: the files made
# here read, files and a directory written, a program copied in and run
# from it, df, umount; NTFS mounted again and read back. Afterwards the
# ext4 image is taken out of the disk and checked (e2fsck -fn) and its new
# files compared. Also the cost: 16 MiB written, then read after a fresh
# mount and again, on the same image through fuse2fs and through the
# kernel's ext4 (a loop device), dd's rates.
# The packages (Alpine 3.24, x86_64: fuse2fs, fuse3, ntfs-3g and their
# libraries) are fetched once into PAYLOAD (default
# $RAINYDAY_PAYLOAD/alpine-fuse); the Alpine root is USERLAND (default the
# live image's, ~/.cache/rainyday-live-userland). Needs mke2fs and mkntfs.
# Prints "fuse-alpine: PASS" or what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
pay=${PAYLOAD:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/alpine-fuse}
userland=${USERLAND:-$HOME/.cache/rainyday-live-userland}
mirror=https://dl-cdn.alpinelinux.org/alpine/v3.24/main/x86_64
pkgs="fuse2fs-1.47.4-r0 fuse3-libs-3.18.3-r0 fuse3-3.18.3-r0 fuse-common-3.18.3-r0 ntfs-3g-2026.2.25-r0
ntfs-3g-libs-2026.2.25-r0 ntfs-3g-progs-2026.2.25-r0 e2fsprogs-libs-1.47.4-r0 libblkid-2.42.3-r1
libcom_err-1.47.4-r0 libuuid-2.42.3-r1 libeconf-0.8.3-r0"
cpkgs="fuse-exfat-1.4.0-r2"              # (Alpine's community repository)
mkdir -p "$pay"
for p in $pkgs; do
  [[ -s $pay/$p.apk ]] || curl -sfL -o "$pay/$p.apk" "$mirror/$p.apk" || { echo "fuse-alpine: cannot fetch $p"; exit 1; }
done
for p in $cpkgs; do
  [[ -s $pay/$p.apk ]] || curl -sfL -o "$pay/$p.apk" "${mirror%/main/x86_64}/community/x86_64/$p.apk" || { echo "fuse-alpine: cannot fetch $p"; exit 1; }
done
pkgs="$pkgs $cpkgs"
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-fuse.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
root=$work/root
cp -a "$userland" "$root"
for p in $pkgs; do
  tar -xzf "$pay/$p.apk" -C "$root" --exclude='.PKGINFO' --exclude='.SIGN*' --exclude='.pre-*' \
    --exclude='.post-*' --exclude='.trigger' 2>/dev/null
done
mkdir -p "$work/seed/sub"
echo "from the host" > "$work/seed/hello.txt"
echo inner > "$work/seed/sub/inner.txt"
mke2fs -q -t ext4 -d "$work/seed" "$root/root/e.img" 48M || exit 1
truncate -s 32M "$root/root/n.img"
mkntfs -F -Q -q "$root/root/n.img" >/dev/null 2>&1 || { echo "fuse-alpine: mkntfs failed"; exit 1; }
truncate -s 32M "$root/root/x.img"
mkfs.exfat -L RDEXFAT "$root/root/x.img" >/dev/null 2>&1 || { echo "fuse-alpine: mkfs.exfat failed"; exit 1; }
CMDS='mkdir -p /mnt/e /mnt/n; fuse2fs /root/e.img /mnt/e 2>/dev/null; echo "fz: fuse2fs $?"; '\
'echo "fz: read $(cat /mnt/e/hello.txt) $(cat /mnt/e/sub/inner.txt)"; echo written > /mnt/e/new.txt; mkdir /mnt/e/dir2; '\
'cp /bin/busybox /mnt/e/echo; echo "fz: ran $(/mnt/e/echo from-ext4)"; echo "fz: df $(df /mnt/e | tail -1 | wc -w)"; '\
'dd if=/dev/zero of=/mnt/e/z bs=64k count=256 2>&1 | grep -o "[0-9.]* *[KMG]*B/s" | sed "s/^/fz: fuse write /"; umount /mnt/e; fuse2fs /root/e.img /mnt/e 2>/dev/null; '\
'dd if=/mnt/e/z of=/dev/null bs=64k 2>&1 | grep -o "[0-9.]* *[KMG]*B/s" | sed "s/^/fz: fuse read cold /"; dd if=/mnt/e/z of=/dev/null bs=64k 2>&1 | grep -o "[0-9.]* *[KMG]*B/s" | sed "s/^/fz: fuse read again /"; rm /mnt/e/z; umount /mnt/e; '\
'mount -o loop /root/e.img /mnt/e; dd if=/dev/zero of=/mnt/e/z bs=64k count=256 2>&1 | grep -o "[0-9.]* *[KMG]*B/s" | sed "s/^/fz: kernel write /"; umount /mnt/e; mount -o loop /root/e.img /mnt/e; '\
'dd if=/mnt/e/z of=/dev/null bs=64k 2>&1 | grep -o "[0-9.]* *[KMG]*B/s" | sed "s/^/fz: kernel read cold /"; dd if=/mnt/e/z of=/dev/null bs=64k 2>&1 | grep -o "[0-9.]* *[KMG]*B/s" | sed "s/^/fz: kernel read again /"; rm /mnt/e/z; umount /mnt/e; '\
'fuse2fs /root/e.img /mnt/e 2>/dev/null; umount /mnt/e; echo "fz: umount $?"; ntfs-3g /root/n.img /mnt/n 2>/dev/null; echo "fz: ntfs-3g $?"; '\
'echo ntfs-file > /mnt/n/a.txt; mkdir /mnt/n/d; echo "fz: ntfs root $(stat -c %A /mnt/n)"; umount /mnt/n; '\
'ntfs-3g /root/n.img /mnt/n 2>/dev/null; echo "fz: ntfs again $(cat /mnt/n/a.txt) $(ls -d /mnt/n/d)"; umount /mnt/n; '\
'mkdir -p /mnt/x; mount.exfat-fuse /root/x.img /mnt/x 2>/dev/null; echo "fz: exfat $?"; echo exfat-file > "/mnt/x/A long exFAT name.txt"; mkdir /mnt/x/d; '\
'cp /bin/busybox /mnt/x/bb; mv /mnt/x/bb /mnt/x/d/bb; umount /mnt/x; mount.exfat-fuse /root/x.img /mnt/x 2>/dev/null; '\
'echo "fz: exfat again $(cat "/mnt/x/A long exFAT name.txt") $(cmp /mnt/x/d/bb /bin/busybox && echo same)"; umount /mnt/x; echo "fz: done"'
out=$(CMDS="$CMDS" WAIT=${WAIT:-120} KEEP=1 "$here/alpineboot.sh" "$kernel" "$root" 2>&1)
disk=$(echo "$out" | sed -n 's/^work dir \(.*\) (kept)$/\1/p')
echo "$out" | grep -a '^fz: ' | grep -v 'fz: \$'
ok=1
need() { echo "$out" | grep -aq "$1" || { echo "fuse-alpine: missing: $1"; ok=0; }; }
need '^fz: fuse2fs 0'
need '^fz: read from the host inner'
need '^fz: ran from-ext4'
need '^fz: df 6'
need '^fz: umount 0'
need '^fz: ntfs-3g 0'
need '^fz: ntfs root drwxrwxrwx'
need '^fz: ntfs again ntfs-file /mnt/n/d'
need '^fz: exfat 0'
need '^fz: exfat again exfat-file same'
need '^fz: done'
if [[ -n $disk && -f $disk/disk.img ]]; then
  debugfs -R "dump /root/e.img $work/e.img" "$disk/disk.img" >/dev/null 2>&1
  if e2fsck -fn "$work/e.img" >/dev/null 2>&1; then
    echo "fuse-alpine: the ext4 image is clean after fuse2fs"
  else
    echo "fuse-alpine: e2fsck found errors"; ok=0
  fi
  [[ $(debugfs -R 'cat /new.txt' "$work/e.img" 2>/dev/null) == written ]] || { echo "fuse-alpine: new.txt not on the image"; ok=0; }
  cmp -s <(debugfs -R 'cat /echo' "$work/e.img" 2>/dev/null) "$root/bin/busybox" || { echo "fuse-alpine: the copied program differs"; ok=0; }
  debugfs -R "dump /root/x.img $work/x.img" "$disk/disk.img" >/dev/null 2>&1
  if fsck.exfat -n "$work/x.img" >"$work/x.fsck" 2>&1; then
    echo "fuse-alpine: the exFAT image is clean after fuse-exfat"
  else
    echo "fuse-alpine: fsck.exfat:"; head -5 "$work/x.fsck"; ok=0
  fi
  [[ ${KEEP:-} == 1 ]] || rm -rf -- "$disk"
else
  echo "fuse-alpine: no disk kept"; ok=0
fi
[[ $ok == 1 ]] && echo "fuse-alpine: PASS" || { echo "fuse-alpine: FAIL"; exit 1; }
