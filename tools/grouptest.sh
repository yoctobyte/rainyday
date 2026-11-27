#!/usr/bin/env bash
# Rainyday isolation groups (ticket 0036): two q35 machines with an Intel
# IOMMU and interrupt remapping, user/grouptest comparing the groups the
# kernel makes (/sys/kernel/iommu_groups) with the ones Linux makes there,
# worked out by Linux's rules (drivers/iommu/iommu.c, pci_device_group),
# and checking that a gated device sharing its group opens only with
# CAP_SYS_RAWIO while one alone opens without it.
#   tools/grouptest.sh KERNEL.elf [BUSYBOX]
#   KEEP=1     keep the work directory (console logs in it)
# bridge: a conventional pci-bridge at 00:03 (bus 1: e1000 at 01:01, a gated
#   pcnet at 01:02): one group, aliased by the bridge; a pcie-pci-bridge
#   behind root port 00:04 (bus 3: rtl8139 at 03:01): the bridge's group;
#   root port 00:05 (ACS) with a gated NVMe alone; root port 00:06 with
#   ACS off and a gated e1000e: the port's group.
# multifunction: a gated pcnet at 00:03.0 and an e1000 at 00:03.1 (no ACS:
#   one group), root ports at 00:04.0 and 00:04.1 (ACS: apart) with a gated
#   NVMe behind 00:04.1, and q35's own 00:1f.0/2/3 (one group).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") bb=${2:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-group.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
gcc -O2 -Wall -static -o "$work/grouptest" "$here/../user/grouptest.c" || exit 1
truncate -s 1M "$work/disk.img"
fails=0
run() {                                 # NAME EXPECTED QEMU-ARGS...
  local name=$1 want=$2
  shift 2
  printf '#!/bin/ash\ncd /\n/bin/grouptest -i "%s"\necho GROUP-DONE\n' \
    "$want" > "$work/run.sh"
  "$here/mkroot-busybox.sh" "$work/$name.cpio" "$bb" "$work/run.sh" "bin/grouptest=$work/grouptest" >/dev/null
  timeout 120 nice qemu-system-x86_64 -enable-kvm -cpu host -machine q35,kernel-irqchip=split \
    -device intel-iommu,intremap=on -vga none -nic none -kernel "$kernel" -m 512M \
    -serial "file:$work/$name.console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    -initrd "$work/$name.cpio" -drive "file=$work/disk.img,if=none,id=d,format=raw" "$@" \
    -append "vfio-pci.ids=1022:2000,1b36:0010,8086:10d3" </dev/null >/dev/null 2>&1
  grep -aE 'grouptest|vfio:|panic|trap' "$work/$name.console" | sed "s/^/$name: /"
  if grep -aq '^grouptest: ok' "$work/$name.console"; then echo "grouptest $name: PASS"
  else echo "grouptest $name: FAIL"; fails=$((fails + 1)); fi
}
run bridge "0:00:00.0 1:00:03.0,01:01.0,01:02.0 2:00:04.0 3:00:05.0 4:00:06.0,05:00.0 5:00:1f.0,00:1f.2,00:1f.3 6:02:00.0,03:01.0 7:04:00.0" \
  -device pci-bridge,id=br,chassis_nr=1,addr=3 -device e1000,bus=br,addr=1 -device pcnet,bus=br,addr=2 \
  -device pcie-root-port,id=rp1,chassis=2,addr=4 -device pcie-pci-bridge,id=pb,bus=rp1 -device rtl8139,bus=pb,addr=1 \
  -device pcie-root-port,id=rp2,chassis=3,addr=5 -device nvme,bus=rp2,drive=d,serial=g1 \
  -device pcie-root-port,id=rp3,chassis=4,addr=6,disable-acs=on -device e1000e,bus=rp3
run multifunction "0:00:00.0 1:00:03.0,00:03.1 2:00:04.0 3:00:04.1 4:00:1f.0,00:1f.2,00:1f.3 5:02:00.0" \
  -device pcnet,addr=3.0,multifunction=on -device e1000,addr=3.1 \
  -device pcie-root-port,id=rpa,chassis=1,addr=4.0,multifunction=on -device pcie-root-port,id=rpb,chassis=2,addr=4.1 \
  -device nvme,bus=rpb,drive=d,serial=g1
[[ $fails == 0 ]]
