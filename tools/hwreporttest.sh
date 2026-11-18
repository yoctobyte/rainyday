#!/usr/bin/env bash
# The PCI functions in /sys/bus/pci/devices and rainyday-hwreport: a q35
# machine with a disk on AHCI, NVMe and virtio, an e1000e and an xHCI kept
# for the gate; busybox's lspci -k must name each one's driver (ahci, nvme,
# virtio-pci, e1000, vfio-pci) and the report must list every function.
#   tools/hwreporttest.sh KERNEL.elf BUSYBOX
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-hw.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
echo "hw: lspci"
lspci -k
echo "hw: report"
/usr/sbin/rainyday-hwreport /tmp/r.txt > /dev/null
sed -n '/^== PCI/,/^$/p' /tmp/r.txt
echo "hw: functions $(ls /sys/bus/pci/devices | wc -l), listed $(grep -c '^0000:' /tmp/r.txt)"
echo HW-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
for d in a n v; do truncate -s 16M "$work/$d.img"; done
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" \
  "usr/sbin/rainyday-hwreport=$here/live/rainyday-hwreport" >/dev/null
timeout 90 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot -nic none \
  -drive "file=$work/a.img,if=none,id=a,format=raw" -device ide-hd,drive=a,bus=ide.0 \
  -drive "file=$work/n.img,if=none,id=n,format=raw" -device nvme,drive=n,serial=hw \
  -drive "file=$work/v.img,if=virtio,format=raw" -device e1000e -device qemu-xhci \
  -append "vfio-pci.ids=1b36:000d" </dev/null >/dev/null 2>&1
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^hw:\|^0000:\|^[0-9a-f][0-9a-f]:' "$c"
ok=1
for drv in "1f.2 Class 0106: 8086:2922 ahci" "Class 0108: 1b36:0010 nvme" "Class 0100: 1af4:1001 virtio-pci" \
           "Class 0200: 8086:10d3 e1000" "Class 0c03: 1b36:000d vfio-pci"; do
  grep -aq -- "$drv\$" "$c" || { echo "hwreporttest: no line '$drv'"; ok=0; }
done
n=$(grep -ao 'hw: functions [0-9]*, listed [0-9]*' "$c")
read -r f l <<< "$(sed 's/hw: functions \([0-9]*\), listed \([0-9]*\)/\1 \2/' <<< "$n")"
[[ -n ${f:-} && $f -gt 5 && $f == "${l:-}" ]] || { echo "hwreporttest: functions/listed: ${n:-none}"; ok=0; }
if [[ $ok == 1 ]]; then echo "hwreporttest: PASS"; else echo "hwreporttest: FAIL"; exit 1; fi
