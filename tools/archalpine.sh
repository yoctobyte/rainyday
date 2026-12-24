#!/usr/bin/env bash
# A port boots an installed Alpine: root= on an ext4 disk, Alpine's own
# /sbin/init, OpenRC with its services, getty and login on the console. The
# host logs in, runs a few commands, powers off through OpenRC; the disk is
# checked after.
#   tools/archalpine.sh tree ARCH          make $RAINYDAY_ARCHES/ARCH/alpine once (the minirootfs and
#                                          alpine-base, by its own apk under qemu-user; needs the network)
#   tools/archalpine.sh ARCH [KERNEL]      boot it
# CMDS: more to run once logged in. TIMEOUT: seconds for the run (300). QEMU_EXTRA, QEMU_CPU, MACHINE.
# UEFI=1           by UEFI firmware (aarch64), ACPI and all
# GRUB=1           (aarch64) as installed: a GPT disk, GRUB on its EFI system partition, the kernel in /boot;
#                  the firmware finds it by itself, QEMU loads nothing
# BUTTON=1         turned off by the host (QEMU's system_powerdown: ACPI's power button, acpid), not by a command
# DISK=virtio|nvme|ahci   the root disk (virtio). KEEP=1 keeps the work directory.
# Prints "archalpine: ok"; exits 1 unless all was as it should.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
arches=${RAINYDAY_ARCHES:-/scratch/rainyday}
if [[ ${1:-} == tree ]]; then
  arch=$2; d=$arches/$arch
  rm -rf -- "$d/alpine.new"; cp -a "$d/root" "$d/alpine.new"
  t=$d/alpine.new
  # (no scripts: they want a chroot; what they would do is links to busybox, there already, and users, done below)
  emu="qemu-${arch/%armv7/arm}"; [[ $arch == i686 ]] && emu=qemu-i386
  env -u QEMU_CPU "$emu" -L "$t" "$t/sbin/apk" --root "$t" --keys-dir "$t/etc/apk/keys" \
    --repositories-file "$t/etc/apk/repositories" --usermode --no-scripts --no-cache add alpine-base openrc busybox-openrc \
    $([[ $arch == aarch64 ]] && echo grub grub-efi) || exit 1
  chmod -R u+r "$t"                     # (bbsuid is not readable to its owner)
  rm -rf -- "$d/alpine"; mv "$t" "$d/alpine"
  echo "archalpine: $d/alpine is ready"
  exit 0
fi
arch=$1; kernel=${2:-$here/../kernel/build/gcc-$arch/Image}
[[ ( $arch == i686 || $arch == s390x ) && -z ${2:-} ]] && kernel=${kernel%/Image}/rainyday.elf
qemu=${arch%le}; [[ $arch == armv7 ]] && qemu=arm; [[ $arch == i686 ]] && qemu=i386
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-archalpine.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
tty=ttyS0 more=() cpu=() machine=virt bus=pci
case $arch in
  aarch64) tty=ttyAMA0; cpu=(-cpu cortex-a57); more=(-semihosting-config enable=on,target=native) ;;
  armv7) tty=ttyAMA0; cpu=(-cpu cortex-a15); more=(-semihosting-config enable=on,target=native) ;;
  i686) machine=pc; [[ -w /dev/kvm ]] && cpu=(-enable-kvm -cpu host) ;;
  s390x) machine=s390-ccw-virtio; bus=ccw ;;
  ppc64le) tty=hvc0; cpu=(-cpu power9); machine=pseries,cap-cfpc=broken,cap-sbbc=broken,cap-ibs=broken,cap-ccf-assist=off; more=(-nodefaults) ;;
esac
# shellcheck disable=SC2206
[[ -n ${QEMU_CPU:-} ]] && cpu=($QEMU_CPU)
tree=$work/tree; cp -a "$arches/$arch/alpine" "$tree"
sed -i '/^tty[0-9]/d; /^#.*ttyS0/d' "$tree/etc/inittab"
echo "$tty::respawn:/sbin/getty -L 115200 $tty vt100" >> "$tree/etc/inittab"
grep -qx "$tty" "$tree/etc/securetty" || echo "$tty" >> "$tree/etc/securetty"
sed -i 's/^root:[^:]*:/root::/' "$tree/etc/shadow"               # (no password, for the test)
echo alpine-rainyday > "$tree/etc/hostname"
mkdir -p "$tree/etc/network"
printf 'auto lo\niface lo inet loopback\n\nauto eth0\niface eth0 inet dhcp\n' > "$tree/etc/network/interfaces"
echo "/dev/root / ext4 rw,relatime 0 1" > "$tree/etc/fstab"
link() { mkdir -p "$tree/etc/runlevels/$1"; for s in "${@:2}"; do [[ -e $tree/etc/init.d/$s ]] && ln -sf "/etc/init.d/$s" "$tree/etc/runlevels/$1/$s"; done; }
link sysinit devfs dmesg mdev
link boot bootmisc hostname hwclock procfs seedrng sysctl syslog networking
link default crond
[[ ${BUTTON:-} == 1 ]] && link default acpid              # (without an input device to read it ends at once)
link shutdown killprocs mount-ro savecache
[[ ${GRUB:-} == 1 ]] && mkdir -p "$tree/boot" && cp "$kernel" "$tree/boot/vmlinuz-rainyday"
size=$(( $(du -sm "$tree" | cut -f1) + 64 ))
fakeroot sh -c 'chown -R 0:0 "$1"; chown 0:42 "$1/etc/shadow"; mke2fs -q -t ext4 -d "$1" "$2" "$3"' - "$tree" "$work/disk.img" "${size}M" || exit 1
case ${DISK:-virtio} in
  virtio) root=/dev/vda; dev=(-device "virtio-blk-$bus,drive=d0") ;;
  nvme) root=/dev/nvme0n1; dev=(-device nvme,serial=r1,drive=d0) ;;
  ahci) root=/dev/sda; dev=(-device ahci,id=sata -device ide-hd,drive=d0,bus=sata.0) ;;
esac
part=0
boot=(-kernel "$kernel" -append "root=$root rw ${KARGS:-}")
[[ -n ${UEFI:-}${GRUB:-} ]] && more+=(-bios "${AAVMF:-/usr/share/qemu-efi-aarch64/QEMU_EFI.fd}")
if [[ ${GRUB:-} == 1 ]]; then
  part=1 boot=()
  p2=${root}2; [[ $root == *[0-9] ]] && p2=${root}p2
  mv "$work/disk.img" "$work/root.img"
  printf 'search --file --set=root /boot/vmlinuz-rainyday\nlinux /boot/vmlinuz-rainyday root=%s rw %s\nboot\n' "$p2" "${KARGS:-}" > "$work/grub.cfg"
  env -u QEMU_CPU "qemu-$arch" -L "$tree" "$tree/usr/bin/grub-mkimage" -O arm64-efi -d "$tree/usr/lib/grub/arm64-efi" -p /EFI/BOOT \
    -c "$work/grub.cfg" -o "$work/BOOTAA64.EFI" part_gpt fat ext2 normal linux search search_fs_file boot || exit 1
  truncate -s 32M "$work/esp.img"; mkfs.vfat "$work/esp.img" > /dev/null
  mmd -i "$work/esp.img" ::EFI ::EFI/BOOT && mcopy -i "$work/esp.img" "$work/BOOTAA64.EFI" ::EFI/BOOT/ || exit 1
  truncate -s "$((size + 34))M" "$work/disk.img"
  printf 'label: gpt\nstart=1MiB, size=32MiB, type=C12A7328-F81F-11D2-BA4B-00A0C93EC93B\nstart=33MiB, size=%dMiB\n' "$size" | sfdisk -q "$work/disk.img" || exit 1
  dd if="$work/esp.img" of="$work/disk.img" bs=1M seek=1 conv=notrunc status=none
  dd if="$work/root.img" of="$work/disk.img" bs=1M seek=33 conv=notrunc status=none
fi
mkfifo "$work/in"
# shellcheck disable=SC2086
timeout -k 5 "${TIMEOUT:-300}" nice "qemu-system-$qemu" -machine "${MACHINE:-$machine}" "${cpu[@]}" -m 1G "${more[@]}" ${QEMU_EXTRA:-} \
  "${boot[@]}" -drive "file=$work/disk.img,format=raw,if=none,id=d0" "${dev[@]}" \
  -netdev user,id=n0 -device "virtio-net-$bus,netdev=n0" -serial stdio -monitor "unix:$work/mon,server=on,wait=off" -display none -no-reboot \
  < "$work/in" > "$work/console" 2>&1 &
qemu=$!
exec 3> "$work/in"
bad=0
wait_for() { while kill -0 "$qemu" 2>/dev/null; do grep -aq "$1" "$work/console" && return 0; sleep 0.5; done
  grep -aq "$1" "$work/console" || { echo "archalpine: FAIL never '$1'"; bad=1; return 1; }; }
if wait_for "login:"; then
  printf 'root\r' >&3
  if wait_for "alpine-rainyday:~#"; then
    printf '%s\r' "cat /etc/alpine-release; uname -m; rc-status -a; ifconfig eth0 | grep inet; ${CMDS:-true}; dd if=/dev/urandom of=/root/f bs=64k count=64 2>/dev/null; sync; sha256sum /root/f; echo CMDS-\$((6*7))" >&3
    if wait_for "CMDS-42"; then
      if [[ ${BUTTON:-} == 1 ]]; then
        python3 -Ic 'import socket, sys, time; s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(b"system_powerdown\n"); time.sleep(1)' "$work/mon"
      else
        printf 'poweroff\r' >&3
      fi
    fi
  fi
fi
wait "$qemu"; st=$?                      # (33: powered off, by semihosting)
exec 3>&-
tr -d '\r' < "$work/console" | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g' | uniq | sed -n '/OpenRC\|root is/,$p' | tail -n "${LINES_SHOWN:-110}"
[[ $st == 0 || $st == 33 ]] || { echo "archalpine: FAIL qemu status $st"; bad=1; }
grep -aqiE 'crashed|\* ERROR|rainyday: panic|segmentation fault' "$work/console" && { echo "archalpine: FAIL a service or the kernel complained"; bad=1; }
grep -aq "inet addr:10\.0\.2\." "$work/console" || { echo "archalpine: FAIL no address by DHCP"; bad=1; }
if [[ $part == 1 ]]; then dd if="$work/disk.img" of="$work/root.img" bs=1M skip=33 count="$size" status=none; else mv "$work/disk.img" "$work/root.img"; fi
e2fsck -fn "$work/root.img" > "$work/fsck" 2>&1 || { echo "archalpine: FAIL e2fsck"; tail -5 "$work/fsck"; bad=1; }
want=$(tr -d '\r' < "$work/console" | grep -aoE '^[0-9a-f]{64}  /root/f' | head -1 | cut -c1-64)
have=$(debugfs -R "cat /root/f" "$work/root.img" 2>/dev/null | sha256sum | cut -c1-64)
[[ -n $want && $want == "$have" ]] || { echo "archalpine: FAIL the file written is not on the disk"; bad=1; }
[[ $bad == 0 ]] && echo "archalpine: ok"
exit $bad
