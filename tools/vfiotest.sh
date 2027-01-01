#!/usr/bin/env bash
# Rainyday device-gate check: an NVMe disk kept for the gate (vfio-pci.ids=
# 1b36:0010), driven from user space by user/vfiotest (and, with LIB=1,
# by drivers/build/vfiodev_test through the drivers' library too, and
# drivers/build/confine_test: a driver under the real confinement, ticket 0037).
#   tools/vfiotest.sh KERNEL.elf [BUSYBOX]
#   IOMMU=1    q35 with an Intel IOMMU (type1; without: no-IOMMU mode), and an RMRR
#              for the NVMe (intel_iommu=rmrr:): kept identity, the owner kept off it
#   IOMMU=ir   the same with interrupt remapping (a forged interrupt refused)
#   ARCH=aarch64  QEMU's virt; KERNEL its Image, BUSYBOX a static one of its own. IOMMU=1: SMMUv3, GICv3 with an ITS
#              (each message checked for its sender), IOMMU=v2m: SMMUv3, GICv2 (they are not); UEFI=1: by firmware, with ACPI
#   ARCH=riscv64  the same: IOMMU=1: the RISC-V IOMMU, a PLIC (no messages at all: ARGS=intx), IOMMU=imsic: with messages,
#              IOMMU=pci: with messages, the IOMMU a PCI function; UEFI=1 as above
#              (IOMMU=pci UEFI=1 wants GATEAT=1f: QEMU 10.2's RIMT names only what comes after the IOMMU)
#   ARGS=intx  vfiotest with the legacy interrupt line instead of MSI-X
#   DRIVERS=build-pxx  (with LIB=1) the library test as pxx built it
#   CMDLINE=.. more for the kernel's command line (e.g. trace=vfiodev_test)
#   KEEP=1     keep the work directory (console log in it)
# Also the gate's placement rule for BARs (ticket 0034), through its test
# hook vfio.check_bar=: RAM, the interrupt window, another device's BAR and
# (q35) the PCIe configuration window refused; a free address allowed.
# A PCI bridge asked for as well (1b36:0001) is refused (ticket 0035), and
# user/dmaforktest checks DMA-mapped pages across fork (0056; needs IOMMU=).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") bb=${2:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-vfio.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cc=(gcc -static)
[[ -n ${ARCH:-} ]] && cc=("$here/arch-cc.sh")
"${cc[@]}" -O2 -o "$work/vfiotest" "$here/../user/vfiotest.c" 2>/dev/null || exit 1
"${cc[@]}" -O2 -o "$work/dmaforktest" "$here/../user/dmaforktest.c" 2>/dev/null || exit 1
extra=("bin/vfiotest=$work/vfiotest" "bin/dmaforktest=$work/dmaforktest")
printf '#!/bin/ash\ncd /\n/bin/vfiotest %s\n/bin/dmaforktest\n' "${ARGS:-}" > "$work/run.sh"
if [[ -n ${LIB:-} ]]; then
  t=$here/../drivers/${DRIVERS:-build${ARCH:+-$ARCH}}/vfiodev_test
  [[ -x $t ]] || { echo "vfiotest: make -C drivers first"; exit 1; }
  c=$here/../drivers/${DRIVERS:-build${ARCH:+-$ARCH}}/confine_test
  [[ -x $c ]] || { echo "vfiotest: make -C drivers first (no confine_test)"; exit 1; }
  extra+=("bin/vfiodev_test=$t" "bin/confine_test=$c")
  printf '/bin/vfiodev_test\n/bin/confine_test\n' >> "$work/run.sh"
fi
printf 'echo VFIO-DONE\n' >> "$work/run.sh"
${ARCH:+env BUSYBOX_RUN=qemu-$ARCH} "$here/mkroot-busybox.sh" "$work/u.cpio" "$bb" "$work/run.sh" "${extra[@]}" >/dev/null
truncate -s 1M "$work/gate.img" && printf 'RAINYDAY-VFIO-TEST' | dd of="$work/gate.img" conv=notrunc status=none
machine=()
rmrr=
[[ -n ${IOMMU:-} ]] && rmrr=intel_iommu=rmrr:00:03.0@0xfeffc000+0x4000   # (an RMRR for the NVMe: QEMU's DMAR has none; the range firmware's)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35 -device intel-iommu,intremap=off)
[[ ${IOMMU:-} == ir ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
qemu=(qemu-system-x86_64 -enable-kvm -cpu host "${machine[@]}" -device isa-debug-exit,iobase=0xf4,iosize=0x04)
bars=1000000,fee00000,bar,b0000000,e0000000
if [[ ${ARCH:-} == aarch64 ]]; then
  rmrr='' bars=48000000,bar,20000000 m=virt,gic-version=3
  [[ ${IOMMU:-} == v2m ]] && m=virt,gic-version=2
  qemu=(qemu-system-aarch64 -machine "$m${IOMMU:+,iommu=smmuv3}" -cpu cortex-a57 -smp 2)
  [[ -n ${UEFI:-} ]] && qemu+=(-bios "${AAVMF:-/usr/share/qemu-efi-aarch64/QEMU_EFI.fd}")
fi
if [[ ${ARCH:-} == riscv64 ]]; then
  rmrr='' bars=88000000,bar,20000000 m=virt
  [[ ${IOMMU:-} == imsic || ${IOMMU:-} == pci ]] && m=virt,aia=aplic-imsic
  if [[ ${IOMMU:-} == pci ]]; then
    qemu=(qemu-system-riscv64 -machine "$m" -device riscv-iommu-pci,addr=1e.0 -cpu rv64 -smp 2)
  else
    qemu=(qemu-system-riscv64 -machine "$m${IOMMU:+,iommu-sys=on}" -cpu rv64 -smp 2)
  fi
  [[ -n ${UEFI:-} ]] && qemu+=(-drive "if=pflash,unit=0,format=raw,readonly=on,file=${RISCV_EFI:-/usr/share/qemu-efi-riscv64/RISCV_VIRT_CODE.fd}")
fi
timeout -k 5 "${TIMEOUT:-120}" nice "${qemu[@]}" -kernel "$kernel" -m 512M \
  -serial "file:$work/console" -display none -no-reboot \
  -initrd "$work/u.cpio" -drive "file=$work/gate.img,if=none,id=g,format=raw" -device "nvme,drive=g,serial=gate1${GATEAT:+,addr=$GATEAT}" \
  -device pci-bridge,chassis_nr=1 \
  -append "vfio-pci.ids=1b36:0010,1b36:0001 vfio.check_bar=$bars $rmrr ${CMDLINE:-}" </dev/null >/dev/null 2>&1
grep -aE 'vfio|dmafork|iommu|refused|confine|VFIO-DONE|panic|trap' "$work/console"
want=2; [[ -n ${LIB:-} ]] && want=4
ecam=allowed; [[ -n ${IOMMU:-} ]] && ecam=refused        # (q35's ECAM at 0xb0000000; i440fx has none)
place=$(grep -aoE 'check_bar 0x[0-9a-f]+: [a-z]+' "$work/console" | awk '{print $3}' | tr '\n' ' ')
places="refused refused refused $ecam allowed "; [[ -z ${ARCH:-} ]] || places="refused refused allowed "
if [[ $place != "$places" ]]; then
  echo "vfiotest: FAIL BAR placement: $place(want $places)"; exit 1
fi
if ! grep -aq '(1b36:0001) is not a device.s header (a bridge): refused' "$work/console"; then
  echo "vfiotest: FAIL a bridge was not refused"; exit 1
fi
if [[ -n ${IOMMU:-} && -z ${NOGATE:-} ]] && grep -aq 'ok (no device for the gate)' "$work/console"; then
  echo "vfiotest: FAIL an IOMMU, and no device behind it"; exit 1
fi
ok=$(grep -acE '^(vfiotest|vfiodev_test|dmaforktest|confine_test): ok' "$work/console")
if [[ $ok == "$want" ]]; then echo "vfiotest: PASS"; else echo "vfiotest: FAIL ($ok/$want ok)"; exit 1; fi
