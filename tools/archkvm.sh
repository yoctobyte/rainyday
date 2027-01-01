#!/usr/bin/env bash
# /dev/kvm on a port (aarch64; tickets 0166, 0167): Rainyday, on a machine
# entered at EL2, runs Alpine's QEMU with accel=kvm, and that runs its guests:
# Alpine's Linux and Rainyday itself, each of two CPUs, with a disk they sum.
#   tools/archkvm.sh tree          make $RAINYDAY_ARCHES/aarch64/kvm once: the minirootfs and QEMU, by Alpine's own
#                                  apk under qemu-user, and Alpine's linux-virt (needs the network)
#   tools/archkvm.sh [KERNEL]      run it (the outer machine is emulated: a minute)
# GUESTS="linux rainyday" which. TIMEOUT, QEMU_CPU, QEMU_EXTRA, MACHINE: the outer machine's. INNER: more for the inner QEMU's.
# BUS=device: the disk on virtio-mmio. GMACHINE=,its=off: more for its -machine. KEEP=1 keeps the work directory. Prints "archkvm: ok"; exits 1 otherwise.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
d=${RAINYDAY_ARCHES:-/scratch/rainyday}/aarch64
if [[ ${1:-} == tree ]]; then
  t=$d/kvm.new; rm -rf -- "$d/kvm.new"; cp -a "$d/root" "$t"
  env -u QEMU_CPU qemu-aarch64 -L "$t" "$t/sbin/apk" --root "$t" --keys-dir "$t/etc/apk/keys" \
    --repositories-file "$t/etc/apk/repositories" --usermode --no-scripts --no-cache add qemu-system-aarch64 linux-virt || exit 1
  chmod -R u+r "$t"
  rm -rf -- "$d/kvm"; mv "$t" "$d/kvm"
  echo "archkvm: $d/kvm is ready"
  exit 0
fi
gv=3; [[ ${MACHINE:-} == *gic-version=2* ]] && gv=2         # (the guests' is the machine's)
kernel=${1:-$here/../kernel/build/gcc-aarch64/Image}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-archkvm.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
tree=$work/tree; mkdir -p "$tree" "$work/g/bin" "$work/g/dev" "$work/g/proc" "$work/g/sys"
cp -a "$d/kvm/." "$tree"; rm -rf -- "$tree/lib/firmware"

# the guests' only program: what machine this is, the disk's sum, a sleep by the timer, off
cp "$d/busybox" "$work/g/bin/busybox"; ln -s busybox "$work/g/bin/sh"
v=$(basename "$d"/kvm/lib/modules/*)
for m in virtio_blk virtio_mmio virtio_pci virtio_pci_modern_dev virtio_pci_legacy_dev virtio virtio_ring; do
  find "$d/kvm/lib/modules/$v" -name "$m.ko*" -exec cp {} "$work/g/" \;
done
gunzip -f "$work"/g/*.ko.gz 2>/dev/null
cat > "$work/g/init" <<'EOF'
#!/bin/sh
b=/bin/busybox
$b mount -t devtmpfs d /dev 2>/dev/null; $b mount -t proc p /proc; $b mount -t sysfs s /sys
for m in virtio virtio_ring virtio_pci_modern_dev virtio_pci_legacy_dev virtio_pci virtio_mmio virtio_blk; do [ -e /$m.ko ] && $b insmod /$m.ko 2>/dev/null; done
n=0; while [ ! -b /dev/vda ] && [ $n -lt 50 ]; do $b sleep 0.1; n=$((n + 1)); done
echo "GUEST $($b uname -sm) cpus $($b grep -c ^processor /proc/cpuinfo)"
echo "GUEST disk $($b sha256sum < /dev/vda)"
t=$($b cut -d. -f1 /proc/uptime); $b sleep 2; u=$($b cut -d. -f1 /proc/uptime)
echo "GUEST slept $((u - t))"
echo "GUEST done"
$b poweroff -f
EOF
chmod +x "$work/g/init"
(cd "$work/g" && find . | fakeroot cpio -o -H newc --quiet) > "$tree/guest.cpio"
head -c 1M /dev/urandom > "$tree/guest.img"; sum=$(sha256sum < "$tree/guest.img")
cp "$kernel" "$tree/rainyday"
cat > "$tree/run.sh" <<EOF
#!/bin/sh
mount -t proc p /proc; mount -t sysfs s /sys; mount -t devtmpfs d /dev 2>/dev/null; mount -t tmpfs t /tmp
ls -l /dev/kvm
for g in ${GUESTS:-linux rainyday}; do
  case \$g in linux) k=/boot/vmlinuz-virt ;; *) k=/rainyday ;; esac
  echo "RUN \$g"
  timeout ${INNER_TIMEOUT:-400} qemu-system-aarch64 -machine virt,accel=kvm,gic-version=$gv${GMACHINE:-} -cpu host -smp 2 -m 256M -nodefaults -display none \
    -serial stdio -no-reboot -kernel \$k -initrd /guest.cpio -append "console=ttyAMA0 panic=-1 ${GARGS:-quiet}" \
    -drive file=/guest.img,format=raw,if=none,id=d,readonly=on -device virtio-blk-${BUS:-pci},drive=d ${INNER:-} < /dev/null 2>&1
  echo "RAN \$g \$?"
done
poweroff -f
EOF
chmod +x "$tree/run.sh"
fakeroot sh -c 'chown -R 0:0 "$1"; mke2fs -q -t ext4 -d "$1" "$2" "$3"' - "$tree" "$work/disk.img" "$(( $(du -sm "$tree" | cut -f1) * 11 / 10 + 64 ))M" || exit 1
# (no semihosting: a guest's own HLT would reach the outer emulator, and end all)
# shellcheck disable=SC2086
timeout -k 5 "${TIMEOUT:-900}" nice qemu-system-aarch64 -machine "${MACHINE:-virt,virtualization=on,gic-version=3}" ${QEMU_CPU:--cpu max,pauth-impdef=on} -m 1G -smp "${SMP:-4}" \
  ${QEMU_EXTRA:-} -kernel "$kernel" -append "root=/dev/vda rw init=/run.sh ${KARGS:-}" \
  -drive "file=$work/disk.img,format=raw,if=none,id=d0" -device virtio-blk-pci,drive=d0 \
  -serial "file:$work/console" -display none -no-reboot < /dev/null > /dev/null 2>&1
tr -d '\r' < "$work/console" | grep -a "${SHOW:-GUEST\|^RUN\|^RAN\|kvm\|panic\|FAIL\|qemu-system}"
bad=0
for g in ${GUESTS:-linux rainyday}; do
  said=$(tr -d '\r' < "$work/console" | sed -n "/^RUN $g/,/^RAN $g/p" | grep -a "GUEST\|^RAN")
  # (slept: two seconds, or more on a busy machine)
  for want in "aarch64 cpus 2" "disk $sum" "slept [1-9]" "GUEST done" "RAN $g 0"; do
    grep -aq -- "$want" <<< "$said" || { echo "archkvm: FAIL $g: no '$want'"; bad=1; }
  done
done
[[ $bad == 0 ]] && echo "archkvm: ok"
exit $bad
