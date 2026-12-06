#!/usr/bin/env bash
# NetBSD's USB stack as a process (ticket 0080): drivers/rumpusb (a rump
# kernel with xhci, ehci, hubs) takes QEMU's USB controller through the
# device gate; NetBSD finds its root hub and what is plugged in (a keyboard,
# a tablet, a USB stick: no NetBSD driver for them in this kernel, so each is
# rumpusb's own rdusb, which lists its descriptors: their endpoints are the
# finding).
#   tools/rumpusbtest.sh KERNEL.elf BUSYBOX [RUMPUSB]
#   HC=xhci (qemu-xhci, 1b36:000d, default) | ehci (usb-ehci, 8086:24cd)
#   IOMMU=1   q35 with an Intel IOMMU: the driver confined to its own memory
#   KEEP=1    keep the work directory (console log in it)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 ru=${3:-$here/../drivers/build/rumpusb}
hc=${HC:-xhci}
case $hc in
  xhci) id=1b36:000d dev=qemu-xhci ;;
  ehci) id=8086:24cd dev=usb-ehci ;;
  *) echo "rumpusbtest: no such HC $hc" >&2; exit 2 ;;
esac
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-rusb.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
truncate -s 16M "$work/stick.img"
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
echo "rusb: gate $(ls /dev/vfio | tr '\n' ' ')"
/bin/rumpusb > /tmp/ru.log 2>&1 &
i=0; while [ $i -lt 100 ] && kill -0 $! 2>/dev/null; do usleep 100000; i=$((i+1)); done
sed 's/^/rusb: /' /tmp/ru.log | grep -v '^rusb: *$' | tail -n 60
echo RUSB-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/rumpusb=$ru" >/dev/null
machine=(-machine q35)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host -smp 2 "${machine[@]}" -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -device "$dev,id=hc" -device usb-kbd,bus=hc.0 -device usb-tablet,bus=hc.0 \
  -drive "if=none,id=stick,format=raw,file=$work/stick.img" -device usb-storage,bus=hc.0,drive=stick \
  -append "vfio-pci.ids=$id ${CMDLINE:-}" </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^rusb:' "$c"
ok=1
need() { grep -aq "$1" "$c" || { echo "rumpusbtest: missing: $1"; ok=0; }; }
need '^rusb: rumpusb: up$'
need "^rusb: \[ *[0-9.]*\] usb0 at ${hc}0"
need '^rusb: \[ *[0-9.]*\] uhub0 at usb0'
[[ $(grep -ac '^rusb: \[ *[0-9.]*\] rdusb[0-9]* at uhub' "$c") -ge 3 ]] || { echo "rumpusbtest: fewer than 3 devices taken by rdusb"; ok=0; }
need '^rusb: \[ *[0-9.]*\] rdusb[0-9]*:    endpoint 81 in interrupt'      # (the keyboard's, or the tablet's)
need '^rusb: \[ *[0-9.]*\] rdusb[0-9]*:    endpoint [0-9a-f]* out bulk'     # (the stick's)
grep -aq '^RUSB-DONE' "$c" || { echo "rumpusbtest: did not finish"; ok=0; }
if [[ $ok == 1 ]]; then echo "rumpusbtest: PASS"; else echo "rumpusbtest: FAIL"; exit 1; fi
