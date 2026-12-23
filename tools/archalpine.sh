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
  env -u QEMU_CPU "qemu-$arch" -L "$t" "$t/sbin/apk" --root "$t" --keys-dir "$t/etc/apk/keys" \
    --repositories-file "$t/etc/apk/repositories" --usermode --no-scripts --no-cache add alpine-base openrc busybox-openrc || exit 1
  chmod -R u+r "$t"                     # (bbsuid is not readable to its owner)
  rm -rf -- "$d/alpine"; mv "$t" "$d/alpine"
  echo "archalpine: $d/alpine is ready"
  exit 0
fi
arch=$1; kernel=${2:-$here/../kernel/build/gcc-$arch/Image}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-archalpine.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
tty=ttyS0 more=() cpu=() machine=virt
case $arch in
  aarch64) tty=ttyAMA0; cpu=(-cpu cortex-a57); more=(-semihosting-config enable=on,target=native) ;;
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
link shutdown killprocs mount-ro savecache
size=$(( $(du -sm "$tree" | cut -f1) + 64 ))
fakeroot sh -c 'chown -R 0:0 "$1"; chown 0:42 "$1/etc/shadow"; mke2fs -q -t ext4 -d "$1" "$2" "$3"' - "$tree" "$work/disk.img" "${size}M" || exit 1
case ${DISK:-virtio} in
  virtio) root=/dev/vda; dev=(-device virtio-blk-pci,drive=d0) ;;
  nvme) root=/dev/nvme0n1; dev=(-device nvme,serial=r1,drive=d0) ;;
  ahci) root=/dev/sda; dev=(-device ahci,id=sata -device ide-hd,drive=d0,bus=sata.0) ;;
esac
mkfifo "$work/in"
# shellcheck disable=SC2086
timeout -k 5 "${TIMEOUT:-300}" nice "qemu-system-${arch%le}" -machine "${MACHINE:-$machine}" "${cpu[@]}" -m 1G "${more[@]}" ${QEMU_EXTRA:-} \
  ${UEFI:+-bios /usr/share/qemu-efi-aarch64/QEMU_EFI.fd} -kernel "$kernel" -append "root=$root rw ${KARGS:-}" -drive "file=$work/disk.img,format=raw,if=none,id=d0" "${dev[@]}" \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0 -serial stdio -monitor none -display none -no-reboot \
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
    wait_for "CMDS-42" && printf 'poweroff\r' >&3
  fi
fi
wait "$qemu"; st=$?                      # (33: powered off, by semihosting)
exec 3>&-
tr -d '\r' < "$work/console" | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g' | uniq | sed -n '/OpenRC\|root is/,$p' | tail -n "${LINES_SHOWN:-110}"
[[ $st == 0 || $st == 33 ]] || { echo "archalpine: FAIL qemu status $st"; bad=1; }
grep -aqiE 'crashed|\* ERROR|rainyday: panic|segmentation fault' "$work/console" && { echo "archalpine: FAIL a service or the kernel complained"; bad=1; }
grep -aq "inet addr:10\.0\.2\." "$work/console" || { echo "archalpine: FAIL no address by DHCP"; bad=1; }
e2fsck -fn "$work/disk.img" > "$work/fsck" 2>&1 || { echo "archalpine: FAIL e2fsck"; tail -5 "$work/fsck"; bad=1; }
want=$(tr -d '\r' < "$work/console" | grep -aoE '^[0-9a-f]{64}  /root/f' | head -1 | cut -c1-64)
have=$(debugfs -R "cat /root/f" "$work/disk.img" 2>/dev/null | sha256sum | cut -c1-64)
[[ -n $want && $want == "$have" ]] || { echo "archalpine: FAIL the file written is not on the disk"; bad=1; }
[[ $bad == 0 ]] && echo "archalpine: ok"
exit $bad
