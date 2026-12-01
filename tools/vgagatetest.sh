#!/usr/bin/env bash
# The device gate's legacy VGA ports (user/vgagatetest): QEMU's standard VGA
# and an NVMe kept for the gate (vfio-pci.ids), the console on the serial
# port. pc (no IOMMU) by default; IOMMU=1: q35 with VT-d.
#   tools/vgagatetest.sh KERNEL.elf [BUSYBOX]
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") bb=${2:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx2829}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-vga.XXXXXX") || exit 2
trap '[[ ${KEEP:-} == 1 ]] && echo "vgagatetest: kept $work" || rm -rf -- "$work"' EXIT
gcc -O2 -static -idirafter "$here/../include/uapi" -o "$work/vgagatetest" "$here/../user/vgagatetest.c" || exit 1
printf '#!/bin/ash\ncd /\n/bin/vgagatetest\necho VGA-DONE\n' > "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/u.cpio" "$bb" "$work/run.sh" "bin/vgagatetest=$work/vgagatetest" >/dev/null
truncate -s 1M "$work/n.img"
machine=(-machine pc)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35 -device intel-iommu,intremap=off)
timeout 120 nice qemu-system-x86_64 -enable-kvm -cpu host "${machine[@]}" -vga std -kernel "$kernel" -m 512M \
  -serial "file:$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -initrd "$work/u.cpio" -drive "file=$work/n.img,if=none,id=n,format=raw" -device nvme,drive=n,serial=n1 \
  -append "console=ttyS0 vfio-pci.ids=1234:1111,1b36:0010 ${CMDLINE:-}" </dev/null >/dev/null 2>&1
grep -aE 'vgagatetest|panic|trap' "$work/console"
grep -aq '^vgagatetest: ok' "$work/console" && echo "vgagatetest: PASS" || { echo "vgagatetest: FAIL"; exit 1; }
