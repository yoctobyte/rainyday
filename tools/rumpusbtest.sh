#!/usr/bin/env bash
# NetBSD's USB stack as a process (ticket 0080): drivers/rumpusb (a rump
# kernel with xhci, ehci, hubs) takes QEMU's USB controller through the
# device gate; NetBSD finds its root hub and what is plugged in (a keyboard,
# a tablet, a USB stick: no NetBSD driver for them in this kernel, so each is
# rumpusb's own rdusb, which lists its descriptors: their endpoints are the
# finding).
# With LIBUSB (drivers/libusb/build.sh's output directory), route A too:
# libusb's own examples, built with Rainyday's backend, reach those devices
# through rumpusb's socket: listdevs lists them, xusb talks to the stick
# (its strings: control transfers; SCSI INQUIRY, READ CAPACITY and a block
# read: bulk out and in).
# With LINUXUSB (stock libusb's listdevs and xusb, built for Linux), route
# B: the same through the kernel's usbfs (/dev/bus/usb, sysfs's
# bus/usb/devices), served by the same rumpusb over /dev/usb-host.
# Both: usbreset (drivers/libusb) resets the stick twice, and it still reads.
#   tools/rumpusbtest.sh KERNEL.elf BUSYBOX [RUMPUSB [LIBUSB [LINUXUSB]]]
#   HC=xhci (qemu-xhci, 1b36:000d, default) | ehci (usb-ehci, 8086:24cd)
#   IOMMU=1   q35 with an Intel IOMMU: the driver confined to its own memory
#   KEEP=1    keep the work directory (console log in it)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 ru=${3:-$here/../drivers/build/rumpusb} lu=${4:-} ku=${5:-}
hc=${HC:-xhci}
case $hc in
  xhci) id=1b36:000d dev=qemu-xhci ;;
  ehci) id=8086:24cd dev=usb-ehci ;;
  *) echo "rumpusbtest: no such HC $hc" >&2; exit 2 ;;
esac
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-rusb.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
truncate -s 16M "$work/stick.img"
printf 'RAINYDAY-RPUSB-BLOCK0' | dd of="$work/stick.img" conv=notrunc status=none   # (xusb reads block 0)
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run
mount -t proc proc /proc
mount -t sysfs sys /sys
echo "rusb: gate $(ls /dev/vfio | tr '\n' ' ')"
/bin/rumpusb > /tmp/ru.log 2>&1 &
i=0; while [ $i -lt 100 ] && kill -0 $! 2>/dev/null; do usleep 100000; i=$((i+1)); done
sed 's/^/rusb: /' /tmp/ru.log | grep -v '^rusb: *$' | tail -n 60
if [ -x /bin/listdevs ]; then
  /bin/listdevs 2>&1 | sed 's/^/lusb: listdevs: /'
  /bin/xusb 46f4:0001 2>&1 | grep -v '^  000000[1-9a-f]' | sed 's/^/lusb: xusb: /' | tail -n 60
  /bin/usbreset 46f4:0001 2>&1 | sed 's/^/lusb: /'
  /bin/xusb 46f4:0001 2>&1 | grep -a 'RAINYDAY' | sed 's/^/lusb: after the resets: /'
  echo "lusb: rumpusb still up: $(kill -0 $! 2>/dev/null && echo yes || echo no)"
fi
if [ -x /bin/listdevs-linux ]; then
  echo "kusb: nodes: $(cd /dev/bus/usb 2>/dev/null && ls */* | tr '\n' ' ')"
  echo "kusb: sysfs: $(ls /sys/bus/usb/devices | tr '\n' ' ')"
  /bin/listdevs-linux 2>&1 | sed 's/^/kusb: listdevs: /'
  /bin/xusb-linux 46f4:0001 2>&1 | grep -v '^  000000[1-9a-f]' | sed 's/^/kusb: xusb: /' | tail -n 60
  /bin/usbreset-linux 46f4:0001 2>&1 | sed 's/^/kusb: /'
  /bin/xusb-linux 46f4:0001 2>&1 | grep -a 'RAINYDAY' | sed 's/^/kusb: after the resets: /'
  echo "kusb: nodes after: $(cd /dev/bus/usb 2>/dev/null && ls */* | tr '\n' ' ')"
  echo "kusb: rumpusb still up: $(kill -0 $! 2>/dev/null && echo yes || echo no)"
fi
tail -n 15 /tmp/ru.log | sed 's/^/rend: /'      # (its last words)
echo RUSB-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
extra=()
[[ -n $lu ]] && extra=("bin/listdevs=$lu/listdevs" "bin/xusb=$lu/xusb" "bin/usbreset=$lu/usbreset")
[[ -n $ku ]] && extra+=("bin/listdevs-linux=$ku/listdevs" "bin/xusb-linux=$ku/xusb" "bin/usbreset-linux=$ku/usbreset")
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/rumpusb=$ru" "${extra[@]}" >/dev/null
machine=(-machine q35)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host -smp 2 "${machine[@]}" -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -device "$dev,id=hc" -device usb-kbd,bus=hc.0 -device usb-tablet,bus=hc.0 \
  -drive "if=none,id=stick,format=raw,file=$work/stick.img" -device usb-storage,bus=hc.0,drive=stick \
  -append "vfio-pci.ids=$id ${CMDLINE:-}" </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^rusb:\|^lusb:\|^kusb:' "$c"
ok=1
need() { grep -aq "$1" "$c" || { echo "rumpusbtest: missing: $1"; ok=0; }; }
need '^rusb: rumpusb: up$'
need "^rusb: \[ *[0-9.]*\] usb0 at ${hc}0"
need '^rusb: \[ *[0-9.]*\] uhub0 at usb0'
[[ $(grep -ac '^rusb: \[ *[0-9.]*\] rdusb[0-9]* at uhub' "$c") -ge 3 ]] || { echo "rumpusbtest: fewer than 3 devices taken by rdusb"; ok=0; }
need '^rusb: \[ *[0-9.]*\] rdusb[0-9]*:    endpoint 81 in interrupt'      # (the keyboard's, or the tablet's)
need '^rusb: \[ *[0-9.]*\] rdusb[0-9]*:    endpoint [0-9a-f]* out bulk'     # (the stick's)
if [[ -n $lu ]]; then
  need '^lusb: listdevs: 46f4:0001'
  need '^lusb: listdevs: 0627:0001'
  need '^lusb: xusb: .*VID:PID 46F4:0001\|^lusb: xusb: *Mass Storage'
  need '^lusb: xusb:.*Max LBA'
  need '^lusb: xusb:.*Block Size'
  need '^lusb: xusb: *00000000  52 41 49 4e 59 44 41 59 2d 52 50 55 53 42 2d 42  RAINYDAY-RPUSB-B'
  grep -aq '^lusb: xusb:.*\(LIBUSB_ERROR\|failed\)' "$c" && { echo "rumpusbtest: xusb reports an error"; ok=0; }
  need '^lusb: usbreset: reset 2: done; product '
  need '^lusb: usbreset: ok$'
  need '^lusb: after the resets: .*RAINYDAY-RPUSB-B'
fi
if [[ -n $ku ]]; then
  need '^kusb: listdevs: 46f4:0001'
  need '^kusb: listdevs: 0627:0001'
  need '^kusb: xusb:.*Max LBA'
  need '^kusb: xusb: *00000000  52 41 49 4e 59 44 41 59 2d 52 50 55 53 42 2d 42  RAINYDAY-RPUSB-B'
  grep -aq '^kusb: xusb:.*\(LIBUSB_ERROR\|failed\)' "$c" && { echo "rumpusbtest: xusb (usbfs) reports an error"; ok=0; }
  need '^kusb: usbreset: reset 2: done; product '
  need '^kusb: usbreset: ok$'
  need '^kusb: after the resets: .*RAINYDAY-RPUSB-B'
  # (a reset keeps the device: the same nodes before and after)
  [[ $(grep -a '^kusb: nodes:' "$c" | cut -d: -f3-) == $(grep -a '^kusb: nodes after:' "$c" | cut -d: -f3-) ]] ||
    { echo "rumpusbtest: /dev/bus/usb changed across the resets"; ok=0; }
fi
grep -aq '^RUSB-DONE' "$c" || { echo "rumpusbtest: did not finish"; ok=0; }
if [[ $ok == 1 ]]; then echo "rumpusbtest: PASS"; else echo "rumpusbtest: FAIL"; exit 1; fi
