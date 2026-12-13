#!/usr/bin/env bash
# tools/usbfstest.sh KERNEL.elf: removable media on USB sticks (ticket 0126):
# NTFS, exFAT and FAT32 images made here, each a USB stick on QEMU's xHCI.
# In the guest: rumpusb (NetBSD's USB stack, as a process) and usbhid -b
# (the class drivers over usbfs, ticket 0089) make each stick a disk
# (/dev/nbdN); Alpine's ntfs-3g and fuse-exfat, unchanged (Alpine 3.24's
# packages, run in the guest only), and drivers/rumpfs for FAT mount them.
# Each gets a long-named file, a directory, a 2 MiB file, a rename and a
# delete; it is unmounted, mounted again and read back. After QEMU the
# images are checked here: ntfsfix -n and ntfscat, fsck.exfat -n,
# fsck.fat -n and mtools, each file compared with what was written.
#   tools/usbfstest.sh KERNEL.elf [BUSYBOX]
#   KEEP=1  keep the work directory (console log in it)
# Needs mkntfs, ntfscat, ntfsfix, mkfs.exfat, fsck.exfat, mkfs.fat,
# fsck.fat, mtools; drivers/build/rumpusb, usbhid, rumpfs; curl (once).
# Prints "usbfstest: PASS" or what failed.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
bb=${2:-${BUSYBOX:-/bin/busybox}}
b=$here/../drivers/build
for p in rumpusb usbhid rumpfs; do [[ -x $b/$p ]] || { echo "usbfstest: no $b/$p"; exit 1; }; done
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-usbfs.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || { chmod -R u+rwX "$work"; rm -rf -- "${work:?}"; }' EXIT

# Alpine's ntfs-3g and fuse-exfat with what they link (musl, libntfs-3g, libfuse3)
pay=${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}
mirror=https://dl-cdn.alpinelinux.org/alpine/v3.24
a=$work/alp
mkdir -p "$a"
for p in udf:main/musl-1.2.6-r3 fuse:main/ntfs-3g-2026.2.25-r0 fuse:main/ntfs-3g-libs-2026.2.25-r0 \
         fuse:main/fuse3-libs-3.18.3-r0 fuse:community/fuse-exfat-1.4.0-r2; do
  dir=$pay/alpine-${p%%:*}; p=${p#*:}; f=$dir/${p#*/}.apk
  mkdir -p "$dir"
  [[ -s $f ]] || curl -sfL -o "$f" "$mirror/${p%%/*}/x86_64/${p#*/}.apk" || { echo "usbfstest: cannot fetch ${p#*/}"; exit 1; }
  tar -xzf "$f" -C "$a" 2>/dev/null
done

truncate -s 48M "$work/n.img" "$work/x.img" "$work/f.img"
mkntfs -F -Q -q -L RDNTFS "$work/n.img" >/dev/null 2>&1 || { echo "usbfstest: mkntfs failed"; exit 1; }
mkfs.exfat -L RDEXFAT "$work/x.img" >/dev/null 2>&1 || { echo "usbfstest: mkfs.exfat failed"; exit 1; }
mkfs.fat -F 32 -n RDFAT "$work/f.img" >/dev/null || { echo "usbfstest: mkfs.fat failed"; exit 1; }
head -c 2097152 /dev/urandom > "$work/two.bin"
sum2=$(md5sum < "$work/two.bin" | cut -d' ' -f1)

cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run /mnt/n /mnt/x /mnt/f
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t tmpfs tmpfs /tmp
/bin/rumpusb > /tmp/ru.log 2>&1 &
i=0; while [ $i -lt 100 ] && ! grep -q 'serving /dev/bus/usb' /tmp/ru.log; do usleep 100000; i=$((i+1)); done
/bin/usbhid -b > /tmp/uh.log 2>&1 &
i=0; while [ $i -lt 100 ] && ! [ -s /sys/block/nbd0/size -a -s /sys/block/nbd1/size -a -s /sys/block/nbd2/size ]; do usleep 100000; i=$((i+1)); done
for d in /dev/nbd0 /dev/nbd1 /dev/nbd2; do
  case "$(dd if=$d bs=1 skip=3 count=8 2>/dev/null)" in
    NTFS*) N=$d ;; EXFAT*) X=$d ;; *) F=$d ;;
  esac
done
echo "uf: disks ntfs ${N:-none} exfat ${X:-none} fat ${F:-none}"
# FS MOUNTCMD...: write, unmount, mount again, read back
one() {
  fs=$1; m=$2; shift 2
  "$@"; sleep 1
  echo "uf: $fs mounted $(grep -c " $m " /proc/mounts)"
  echo "$fs from the guest" > "$m/A long $fs name.txt"
  mkdir "$m/dir" && echo inner > "$m/dir/inner.txt"
  cp /root/two.bin "$m/two.bin"
  echo gone > "$m/gone.txt"; rm "$m/gone.txt"
  mv "$m/dir/inner.txt" "$m/moved.txt"
  sync; umount "$m"; sleep 1
  "$@"; sleep 1
  echo "uf: $fs again $(cat "$m/A long $fs name.txt") $(cat "$m/moved.txt") $(ls "$m/gone.txt" 2>&1 | grep -c 'No such') $(md5sum < "$m/two.bin" | cut -d' ' -f1)"
  umount "$m"; sleep 1
}
[ -n "${N:-}" ] && one ntfs /mnt/n ntfs-3g "$N" /mnt/n
[ -n "${X:-}" ] && one exfat /mnt/x mount.exfat-fuse "$X" /mnt/x
[ -n "${F:-}" ] && one fat /mnt/f sh -c "rumpfs vfat $F /mnt/f &"
echo "uf: rumpusb up $(pidof rumpusb | wc -w) usbhid up $(pidof usbhid | wc -w)"
tail -n 15 /tmp/ru.log /tmp/uh.log | sed 's/^/uf-log: /'
kill $(pidof usbhid) 2>/dev/null; sleep 1; sync
echo "uf: done"
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" \
  "bin/rumpusb=$b/rumpusb" "bin/usbhid=$b/usbhid" "bin/rumpfs=$b/rumpfs" "root/two.bin=$work/two.bin" \
  "bin/ntfs-3g=$a/bin/ntfs-3g" "bin/mount.exfat-fuse=$a/usr/sbin/mount.exfat-fuse" \
  "lib/ld-musl-x86_64.so.1=$a/lib/ld-musl-x86_64.so.1" "lib/libc.musl-x86_64.so.1=$a/lib/ld-musl-x86_64.so.1" \
  "usr/lib/libntfs-3g.so.89=$(realpath "$a/usr/lib/libntfs-3g.so.89")" \
  "usr/lib/libfuse3.so.4=$(realpath "$a/usr/lib/libfuse3.so.4")" >/dev/null || exit 1
sticks=()
for s in n x f; do
  sticks+=(-drive "if=none,id=s$s,format=raw,file=$work/$s.img" -device "usb-storage,bus=hc.0,drive=s$s")
done
timeout "${TIMEOUT:-300}" nice qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -machine q35 -m 1G \
  -kernel "$kernel" -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -device qemu-xhci,id=hc,p2=8,p3=8 "${sticks[@]}" \
  -append "vfio-pci.ids=1b36:000d kmalloc.poison=1" </dev/null >/dev/null 2>"$work/qemu.err"
grep -a '^uf: \|panic' "$work/console"
fail=0
need() { grep -aqE "$1" "$work/console" || { echo "usbfstest: missing: $1"; fail=1; }; }
need '^uf: disks ntfs /dev/nbd. exfat /dev/nbd. fat /dev/nbd.'
for fs in ntfs exfat fat; do
  need "^uf: $fs mounted 1"
  need "^uf: $fs again $fs from the guest inner 1 $sum2"
done
need '^uf: done'
# the images, here
if ntfsfix -n "$work/n.img" > "$work/n.fix" 2>&1; then echo "usbfstest: ntfsfix -n: clean"; else echo "usbfstest: ntfsfix -n:"; tail -3 "$work/n.fix"; fail=1; fi
[[ $(ntfscat "$work/n.img" "/A long ntfs name.txt" 2>/dev/null) == "ntfs from the guest" ]] || { echo "usbfstest: NTFS file not as written"; fail=1; }
ntfscat "$work/n.img" /two.bin 2>/dev/null | cmp -s - "$work/two.bin" || { echo "usbfstest: NTFS two.bin differs here"; fail=1; }
if fsck.exfat -n "$work/x.img" > "$work/x.fsck" 2>&1; then echo "usbfstest: fsck.exfat -n: clean"; else echo "usbfstest: fsck.exfat:"; tail -3 "$work/x.fsck"; fail=1; fi
if fsck.fat -n "$work/f.img" > "$work/f.fsck" 2>&1; then echo "usbfstest: fsck.fat -n: clean"; else echo "usbfstest: fsck.fat:"; tail -3 "$work/f.fsck"; fail=1; fi
export MTOOLS_SKIP_CHECK=1
mcopy -n -i "$work/f.img" ::/two.bin "$work/f.two" 2>/dev/null && cmp -s "$work/f.two" "$work/two.bin" || { echo "usbfstest: FAT two.bin differs here"; fail=1; }
[[ $fail == 0 ]] && echo "usbfstest: PASS" || echo "usbfstest: FAIL"
[[ $fail == 0 ]]
