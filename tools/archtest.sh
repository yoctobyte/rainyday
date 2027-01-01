#!/usr/bin/env bash
# Rainyday on a port's QEMU machine (tickets 0167, 0168, 0171): Alpine's
# minirootfs (mips: OpenWrt's; riscv32: busybox and glibc), unmodified, as the initramfs; a script as /init goes through
# what a shell needs, on each of the port's machines (the end of this file):
# one CPU and several, devices over virtio-mmio and over PCI (virtio, NVMe,
# AHCI, e1000), by messages and by interrupt lines, and a disk hot-added and
# pulled out (archhot.py).
#   tools/archtest.sh ARCH [KERNEL-IMAGE]    (default kernel/build/gcc-ARCH/Image:
#       make -C kernel TOOLCHAIN=gcc PROFILE=ARCH)
# ONLY=name: that machine alone. The machines run side by side (JOBS, 3 at a time).
# Needs tools/arch-fetch.sh's files. "archtest: ok" last.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
arch=${1:?usage: archtest.sh ARCH [IMAGE]}
kernel=${2:-$here/../kernel/build/gcc-$arch/Image}
[[ ( $arch == i686 || $arch == mips || $arch == s390x ) && -z ${2:-} ]] && kernel=${kernel%/Image}/rainyday.elf
payload=${RAINYDAY_ARCHES:-/scratch/rainyday}/$arch
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-arch.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/init" <<'EOF'
#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev 2>/dev/null
mount -t tmpfs tmp /tmp; cd /tmp
t() { if [ "$2" = "$3" ]; then echo "arch: ok $1"; else echo "arch: FAIL $1: got '$2', not '$3'"; fi; }
m=$(sed 's/.*arch=\([a-z0-9_]*\).*/\1/' /proc/cmdline); case $m in armv7|armv6) m=${m}l ;; esac
t machine "$(uname -m)" "$m"
t release "$(. /etc/os-release; echo $ID)" "$(case $m in mips) echo openwrt ;; riscv32) echo busybox ;; *) echo alpine ;; esac)"
t pipeline "$(seq 1 1000 | sort -rn | head -1)" 1000
t arithmetic "$(awk 'BEGIN { printf "%.6f", exp(1) * 3 }')" 8.154845
i=0; while [ $i -lt 100 ]; do (exit 3); [ $? = 3 ] || break; i=$((i + 1)); done
t "100 forks" $i 100
dd if=/dev/urandom of=big bs=64k count=64 2>/dev/null
t "gzip and back" "$(gzip -c big | gunzip | sha256sum)" "$(sha256sum < big)"
trap 'got=usr1' USR1; kill -USR1 $$; t "a signal's handler" "$got" usr1; trap - USR1
sleep 100 & kill $!; wait $!; t "killed" $? 143
t "a fault" "$(sh -c 'kill -SEGV $$'; echo $?)" 139
for i in 1 2 3 4 5 6 7 8; do seq 1 20000 | sha256sum > p$i & done; wait
t "eight at once" "$(cat p? | sort -u | wc -l)" 1
s=$(date +%s); sleep 2; e=$(($(date +%s) - s)); t "two seconds" "$([ $e -ge 2 ] && [ $e -le 4 ] && echo yes || echo $e)" yes
[ $m = armv6l ] || t "the date" "$([ "$(date +%Y)" -ge 2026 ] && echo yes)" yes
usb=$(grep -c usb=1 /proc/cmdline)            # (a disk and a network adapter behind drivers/usbhid, confined)
if [ $usb = 1 ]; then
  usbhid -u 1234 &
  i=0; while [ $i -lt 60 ] && ! { [ -e /sys/class/net/eth0 ] && [ "$(cat /sys/block/nbd0/size)" -gt 0 ]; }; do sleep 1; i=$((i + 1)); done
  ip addr add 10.0.2.15/24 dev eth0
fi
ip link set eth0 up 2>/dev/null
[ $m$usb = armv6l0 ] || t "the network" "$(ping -c 1 -W 3 10.0.2.2 | grep -c 'bytes from')" 1
n=0
for d in vda nvme0n1 sda mmcblk0 nbd0; do
  [ "$(cat /sys/block/$d/size 2>/dev/null || echo 0)" -gt 0 ] || continue
  n=$((n + 1))
  echo "cold: $(sha256sum < /dev/$d)"        # (the host compares these with its images)
  echo "on $d" > /dev/$d; sync; t "the disk $d" "$(dd if=/dev/$d bs=512 count=1 2>/dev/null | head -1)" "on $d"
  dd if=/tmp/big of=/dev/$d bs=64k count=15 conv=fsync 2>/dev/null
  t "$d: 960 KiB there and back" "$(dd if=/dev/$d bs=64k count=15 2>/dev/null | sha256sum)" "$(head -c 983040 /tmp/big | sha256sum)"
  echo "written: $(sha256sum < /dev/$d)"
  t "$d's size" "$(cat /sys/block/$d/size)" 2048
done
t disks $n "$(sed 's/.*disks=\([0-9]*\).*/\1/' /proc/cmdline)"
cat /proc/interrupts
# messages arrive as what this machine has for them (a v2m frame's: from 80 on; LPIs)
want=$(sed 's/.*msi=\([a-z0-9]*\).*/\1/' /proc/cmdline)
case $want in v2m) r='^ *(8[0-9]|9[0-9]|1[0-9][0-9]):' ;; its) r='^819[2-9]:|^82[0-9][0-9]:' ;; vec) r='^ *(3[2-9]|[4-9][0-9]|1[0-9][0-9]|2[0-9][0-9]):' ;; xics) r='XICS-MSI' ;; imsic) r='IMSIC' ;; none) r= ;; *) r=; t "msi=" "$want" "v2m, its, vec, xics, imsic or none" ;; esac
if [ -n "$r" ]; then
  t "message interrupts: 3 disks' or more" "$([ "$(grep -cE "$r" /proc/interrupts)" -ge 3 ] && echo yes)" yes
fi
# a disk put in a slot, read, pulled out, twice (the host does it at these words); a port's own
# slot needs message interrupts, ACPI's none; ppc64le has no slots
if { [ -n "$r" ] && [ "$want" != xics ]; } || grep -q 'slots=acpi' /proc/cmdline; then
  for i in 1 2; do
    echo "HOT-ADD $i"; n=0; while [ ! -e /dev/vdb ] && [ $n -lt 100 ]; do sleep 0.1; n=$((n + 1)); done
    echo "hot: waited $n"; t "hot-added $i" "$( { sha256sum < /dev/vdb; } 2>&1)" "$(sed 's/.*hot=\([0-9a-f]*\).*/\1  -/' /proc/cmdline)"
    grep -E "${r:-:}" /proc/interrupts
    echo "HOT-DEL $i"; n=0; while [ -e /dev/vdb ] && [ $n -lt 200 ]; do sleep 0.1; n=$((n + 1)); done
    t "pulled out $i" "$([ -e /dev/vdb ] || echo gone)" gone
    sleep 1
  done
fi
# the firmware's tables (UEFI): each ACPI table by its name, its length and sum right; SMBIOS's entry point and structures
tables=$(sed 's/.*tables=\([a-z,]*\).*/\1/' /proc/cmdline); T=/sys/firmware/acpi/tables; D=/sys/firmware/dmi/tables
case $tables in *acpi*)
  bad=; for f in $T/*; do n=${f##*/}; [ "$n" = FACS ] && continue
    od -An -v -tu1 "$f" | awk -v n="$n" '{ for (i = 1; i <= NF; i++) { if (c < 4) s = s sprintf("%c", $i); else if (c < 8) l += $i * 256 ^ (c - 4); t += $i; c++ } }
      END { exit !(c && l == c && t % 256 == 0 && substr(n, 1, 4) == s) }' || bad="$bad $n"; done
  t "ACPI tables" "$bad$([ -e $T/DSDT ] && [ -e $T/FACP ] && [ -e $T/APIC ] && echo there)" there ;; esac
case $tables in *smbios*)
  t "SMBIOS entry point" "$(head -c 5 $D/smbios_entry_point)" _SM3_
  t "SMBIOS maker" "$(cat /sys/class/dmi/id/sys_vendor)" QEMU ;; esac
t cpus "$(grep -c ^processor /proc/cpuinfo)" "$(sed 's/.*cpus=\([0-9]*\).*/\1/' /proc/cmdline)"
echo ARCH-DONE
EOF
chmod +x "$work/init"
files=()
if [[ $arch == armv6 ]]; then
  ARCH=$arch "$here/arch-usbhid.sh" "$work/usbhid" || exit 1
  files=("bin/usbhid=$work/usbhid")
fi
"$here/mkcpio.py" "$work/r.cpio" "=$payload/root/" "init=$work/init" "${files[@]}" || exit 1
kernel=$(realpath "$kernel")
run() {                         # run NAME CPUS QEMU-ARGS...: in its own directory, its verdict in "verdict"
  local tables=; case $1 in uefi-acpi*) tables=acpi,smbios ;; uefi*) tables=smbios ;; esac
  local name=$1 n=$2 w=$work/$1 rc hot seeded cold written now more=(); shift 2
  [[ -z ${ONLY:-} || $ONLY == "$name" ]] || return 0
  mkdir "$w"; cd "$w" || exit 1
  names+=("$name")
  [[ $arch == aarch64 || $arch == armv[67] ]] && more=(-semihosting-config enable=on,target=native)
  while (( $(jobs -rp | wc -l) >= ${JOBS:-3} )); do wait -n; done
  (
  for i in 0 1 2; do head -c 1048576 /dev/urandom > "disk$i"; done
  sums() { for ((i = 0; i < disks; i++)); do sha256sum < "disk$i"; done | sort; }
  seeded=$(sums)
  head -c 1048576 /dev/urandom > hot; hot=$(sha256sum < hot | cut -d' ' -f1)
  : > log
  [[ ( $msi == none || $msi == xics ) && ${kargs:-} != *slots=acpi* ]] || "$here/archhot.py" qmp log hot 2>> hotlog &
  timeout -k 5 "${TIMEOUT:-90}" nice "qemu-system-$qemu" "$@" "${more[@]}" -smp "$n" -m "${mem:-512M}" -display none -no-reboot \
    -qmp unix:qmp,server=on,wait=off ${serial:-} -serial stdio $([[ $arch == i686 || $arch == mips || $arch == s390x ]] || echo "-global virtio-mmio.force-legacy=false") \
    -netdev user,id=n0 -drive file=disk0,format=raw,${disk0:-if=none,id=d0} -kernel "$kernel" -initrd "$work/r.cpio" \
    -append "uaccess.strict=1 kmalloc.poison=1 arch=$arch cpus=$n disks=$disks msi=$msi hot=$hot tables=$tables ${kargs:-}" < /dev/null >> log 2>&1
  rc=$?
  # what the guest read before it wrote is what was there; what it wrote is there now
  cold=$(tr -d '\r' < log | sed -n 's/^cold: //p' | sort)
  written=$(tr -d '\r' < log | sed -n 's/^written: //p' | sort)
  now=$(sums)
  [[ $cold == "$seeded" ]] || echo "arch: FAIL the disks read otherwise than the host wrote them" >> log
  [[ $written == "$now" && $now != "$seeded" ]] || echo "arch: FAIL the host's images are not what was written" >> log
  if grep -aq ARCH-DONE log && ! grep -aqE 'arch: FAIL|panic|outside uaccess' log && [[ $rc == "$done" ]]; then
    echo "archtest: $name ok ($(grep -ac 'arch: ok' log) checks)"
  else
    echo "archtest: $name FAIL (QEMU's status $rc)"
    grep -aE 'arch: FAIL|panic|trap|uaccess|rainyday: pid|^HOT|^hot|vdb' log | head -30; cat hotlog 2> /dev/null; tail -5 log
  fi > verdict
  ) &
}
names=()
qemu=${arch%le}; [[ $arch == armv[67] ]] && qemu=arm; [[ $arch == i686 ]] && qemu=i386
done=33                         # QEMU's status after a shutdown
mmio=(-device virtio-net-device,netdev=n0 -device virtio-blk-device,drive=d0)
# PCI: each device on the root bus or behind a port of its own
pci=(-device pcie-root-port,id=p1,chassis=1 -device pcie-root-port,id=p2,chassis=2 -device pcie-root-port,id=p3,chassis=3
     -device pcie-root-port,id=p4,chassis=4 -device virtio-blk-pci,drive=d0,bus=p1
     -drive file=disk1,format=raw,if=none,id=d1 -device nvme,serial=1,drive=d1,bus=p2
     -drive file=disk2,format=raw,if=none,id=d2 -device ich9-ahci,id=sata -device ide-hd,drive=d2,bus=sata.0)
case $arch in
armv6)                          # (a Raspberry Pi: its SD card, the firmware's screen, no clock chip)
  disks=1 msi=none disk0=if=sd
  run raspi0-zero 1 -machine raspi0 -dtb "$payload/dtb/bcm2708-rpi-zero.dtb"
  # USB behind a hub; and this tree's console is the chip's other, small port
  disks=2 serial="-serial null" kargs=usb=1
  run raspi0-zero-w-usb 1 -machine raspi0 -dtb "$payload/dtb/bcm2708-rpi-zero-w.dtb" -device usb-hub,port=1 -device usb-kbd,port=1.1 \
    -drive file=disk1,format=raw,if=none,id=d1 -device usb-storage,drive=d1,port=1.2 -device usb-net,netdev=n0,port=1.3
  ;;
loongarch64)                    # (no devices but on PCI; no way to give QEMU a status)
  done=0 disks=1 msi=none
  virtio=(-device virtio-net-pci,netdev=n0 -device virtio-blk-pci,drive=d0)
  run la464-1 1 -machine virt -cpu la464 "${virtio[@]}"
  run la464-smp4 4 -machine virt -cpu la464 "${virtio[@]}"
  run max-smp2 2 -machine virt -cpu max "${virtio[@]}"
  disks=3 msi=vec
  run pci-msi 2 -machine virt -cpu la464 "${pci[@]}" -device e1000,netdev=n0
  # by UEFI firmware (Debian's qemu-efi-loongarch64, tools/arch-fetch.sh; LOONGARCH_EFI=... another), with ACPI and no device tree
  uefi=${LOONGARCH_EFI:-${RAINYDAY_ARCHES:-/scratch/rainyday}/loongarch64/QEMU_EFI.fd}
  if [[ -r $uefi ]]; then
    run uefi-acpi 2 -machine virt -cpu la464 -bios "$uefi" "${pci[@]}" -device e1000,netdev=n0
  else
    echo "archtest: no $uefi: the UEFI machine left out"
  fi ;;
ppc64le)                        # (PCI by the firmware's calls, a conventional bus)
  done=0 disks=1 msi=none
  pseries=pseries,cap-cfpc=broken,cap-sbbc=broken,cap-ibs=broken,cap-ccf-assist=off     # (what TCG has not)
  virtio=(-nodefaults -device virtio-net-pci,netdev=n0 -device virtio-blk-pci,drive=d0)
  run power9-1 1 -machine $pseries -cpu power9 "${virtio[@]}"
  run power9-smp4 4 -machine $pseries -cpu power9 "${virtio[@]}"
  run power10-smp2 2 -machine $pseries -cpu power10 "${virtio[@]}"
  # (the hypervisor asks for the L1 cache's flush, and names both ways: 0163)
  run power9-flush 2 -machine ${pseries/cfpc=broken/cfpc=workaround} -cpu power9 "${virtio[@]}"
  assist=${pseries/ibs=broken/ibs=workaround}; assist=${assist/ccf-assist=off/ccf-assist=on}
  run power9-branches 2 -machine $assist -cpu power9 "${virtio[@]}"
  run power9-branches-sw 1 -machine ${pseries/ibs=broken/ibs=workaround} -cpu power9 "${virtio[@]}"
  kargs=rfi_flush=ori
  run power9-flush-ori 1 -machine ${pseries/cfpc=broken/cfpc=workaround} -cpu power9 "${virtio[@]}"
  kargs=
  disks=3 msi=xics mem=3G       # (more than the bridge's first DMA window: a bigger one is made)
  run pci-3g 2 -machine $pseries -cpu power9 -nodefaults -device pci-bridge,id=p1,chassis_nr=1 \
    -device virtio-blk-pci,drive=d0,bus=p1,addr=1,disable-legacy=on -drive file=disk1,format=raw,if=none,id=d1 -device nvme,serial=1,drive=d1 \
    -drive file=disk2,format=raw,if=none,id=d2 -device ich9-ahci,id=sata -device ide-hd,drive=d2,bus=sata.0 -device e1000,netdev=n0 ${QEMU_EXTRA:-} ;;
aarch64)
  disks=1 msi=none
  run cortex-a57 1 -machine virt -cpu cortex-a57 "${mmio[@]}"
  run max-el2-gicv3-smp4 4 -machine virt,virtualization=on,gic-version=3 -cpu max "${mmio[@]}"
  kargs=pti=on                  # (KPTI: 0163)
  run cortex-a72-pti 2 -machine virt -cpu cortex-a72 "${mmio[@]}"
  kargs=
  # by UEFI firmware (Debian's and Ubuntu's qemu-efi-aarch64; AAVMF=... another), which has a device tree without ACPI
  uefi=${AAVMF:-/usr/share/qemu-efi-aarch64/QEMU_EFI.fd}
  [[ -r $uefi ]] || echo "archtest: no $uefi: the UEFI machines fail"
  run uefi-smp2 2 -machine virt,acpi=off -cpu cortex-a57 -bios "$uefi" "${mmio[@]}"
  run uefi-el2-gicv3 2 -machine virt,acpi=off,virtualization=on,gic-version=3 -cpu max -bios "$uefi" "${mmio[@]}"
  disks=3 msi=v2m
  run pci-msi 2 -machine virt -cpu cortex-a57 "${pci[@]}" -device e1000,netdev=n0
  msi=its
  run pci-its 2 -machine virt,gic-version=3 -cpu max "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3
  # behind an SMMUv3: the kernel's devices go through it as they are
  run pci-its-smmu 2 -machine virt,gic-version=3,iommu=smmuv3 -cpu max "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3
  # ACPI alone, as servers have it: PCI as the firmware set it up, message interrupts only
  # (-cpu max: edk2 2025.11 itself hangs at EL1 with it, before any kernel)
  run uefi-acpi-its 4 -machine virt,gic-version=3 -cpu neoverse-n1 -bios "$uefi" "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3
  msi=v2m
  run uefi-acpi-v2m 2 -machine virt -cpu cortex-a57 -bios "$uefi" "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3
  run uefi-acpi-el2-gicv2 2 -machine virt,virtualization=on,gic-version=2 -cpu cortex-a72 -bios "$uefi" "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3
  # its slots by ACPI: the Generic Event Device's Notify, _EJ0 (QEMU 10.1 on), not the ports' own
  run uefi-acpi-pcihp 2 -machine virt -cpu cortex-a57 -bios "$uefi" -global acpi-ged.acpi-pci-hotplug-with-bridge-support=on "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3
  # what only the DSDT's code tells: virtio in memory; PCI's lines (no ITS)
  disks=1 msi=none
  run uefi-acpi-mmio 2 -machine virt -cpu cortex-a57 -bios "$uefi" "${mmio[@]}"
  disks=3
  kargs=slots=acpi              # (a card put in: on its slot's line)
  run uefi-acpi-pcihp-lines 2 -machine virt,gic-version=3,its=off -cpu neoverse-n1 -bios "$uefi" -global acpi-ged.acpi-pci-hotplug-with-bridge-support=on "${pci[@]}" -device e1000,netdev=n0
  kargs=
  run uefi-acpi-lines 2 -machine virt,gic-version=3,its=off -cpu neoverse-n1 -bios "$uefi" "${pci[@]}" -device e1000,netdev=n0
  run pci-lines 2 -machine virt,gic-version=3,its=off -cpu max "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3 ;;
armv7)
  disks=1 msi=none
  run cortex-a15 2 -machine virt -cpu cortex-a15 "${mmio[@]}"
  run cortex-a7-el2 4 -machine virt,virtualization=on -cpu cortex-a7 "${mmio[@]}"
  mem=3G                        # (more RAM than the kernel maps)
  run cortex-a15-3g 1 -machine virt -cpu cortex-a15 "${mmio[@]}"
  disks=3 msi=v2m mem=512M
  run pci-msi 2 -machine virt -cpu cortex-a15 "${pci[@]}" -device e1000,netdev=n0
  msi=none
  run pci-lines 2 -machine virt,gic-version=3,its=off -cpu max "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3 ;;
i686)                           # (by KVM where there is one; the old CPUs emulated)
  done=0 disks=1 msi=none
  virtio=(-device virtio-net-pci,netdev=n0 -device virtio-blk-pci,drive=d0)
  host=(-cpu qemu32); [[ -w /dev/kvm ]] && host=(-enable-kvm -cpu host)
  run pentium2 1 -machine pc -cpu pentium2 "${virtio[@]}"
  run pentium3-smp2 2 -machine pc -cpu pentium3 -device e1000,netdev=n0 -device virtio-blk-pci,drive=d0
  mem=3G                        # (more RAM than the kernel maps)
  run host-3g-smp4 4 -machine pc "${host[@]}" "${virtio[@]}"
  mem=512M kargs=pti=on         # (KPTI: 0163)
  run max-smp2 2 -machine q35 -cpu max "${virtio[@]}"
  run pentium2-pti 1 -machine pc -cpu pentium2 "${virtio[@]}"
  kargs=
  disks=3 msi=vec
  run pci-msi 2 -machine q35 "${host[@]}" "${pci[@]}" -device e1000,netdev=n0 ;;
mips)                           # (one CPU, no messages; the CPUs without and with an FPU)
  done=0 disks=1 msi=none mem=256M
  virtio=(-device virtio-net-pci,netdev=n0 -device virtio-blk-pci,drive=d0)
  run 24kc 1 -machine malta -cpu 24Kc "${virtio[@]}"
  run 24kf 1 -machine malta -cpu 24Kf "${virtio[@]}"
  run 74kf 1 -machine malta -cpu 74Kf "${virtio[@]}"
  disks=3                       # (what is little-endian in their memory, on a big-endian CPU)
  run 24kf-pci 1 -machine malta -cpu 24Kf -device virtio-blk-pci,drive=d0 -device e1000,netdev=n0 \
    -drive file=disk1,format=raw,if=none,id=d1 -device nvme,serial=1,drive=d1 \
    -drive file=disk2,format=raw,if=none,id=d2 -device ich9-ahci,id=sata -device ide-hd,drive=d2,bus=sata.0 ;;
s390x)                          # (no PCI: channel devices)
  done=0 disks=1 msi=none
  virtio=(-device virtio-net-ccw,netdev=n0 -device virtio-blk-ccw,drive=d0)
  run qemu-1 1 -machine s390-ccw-virtio -cpu qemu "${virtio[@]}"
  run max-smp4 4 -machine s390-ccw-virtio -cpu max "${virtio[@]}"
  kargs=nobp=1                  # (branch prediction limited in the kernel, or at least asked for: 0163)
  run max-nobp-smp2 2 -machine s390-ccw-virtio -cpu max "${virtio[@]}"
  kargs=
  mem=5G                        # (more RAM than is mapped without large pages)
  run z13-5g-smp2 2 -machine s390-ccw-virtio -cpu max,vxeh=off,vxeh2=off "${virtio[@]}" ;;
riscv64)
  disks=1 msi=none
  run sv39-1 1 -machine virt -cpu rv64,sv48=off,sv57=off,sstc=off "${mmio[@]}"
  run rv64-smp4 4 -machine virt -cpu rv64 "${mmio[@]}"
  run rva23-smp2 2 -machine virt -cpu rva23s64 "${mmio[@]}"
  # by UEFI firmware (Debian's and Ubuntu's qemu-efi-riscv64; RISCV_EFI=... another), which has a device tree without ACPI
  uefi=${RISCV_EFI:-/usr/share/qemu-efi-riscv64/RISCV_VIRT_CODE.fd}
  if [[ -r $uefi ]]; then
    run uefi-smp2 2 -machine virt,acpi=off -cpu rv64 -drive "if=pflash,unit=0,format=raw,readonly=on,file=$uefi" "${mmio[@]}"
  else
    echo "archtest: no $uefi: the UEFI machine left out"
  fi
  disks=3
  run pci-lines 2 -machine virt -cpu rv64 "${pci[@]}" -device e1000,netdev=n0
  # the newer interrupt controllers: an APLIC alone; with IMSICs (messages; the lines as such)
  run aplic-lines 2 -machine virt,aia=aplic -cpu rv64 "${pci[@]}" -device e1000,netdev=n0
  msi=imsic
  run imsic 2 -machine virt,aia=aplic-imsic -cpu max "${pci[@]}" -device e1000,netdev=n0
  [[ $arch == riscv32 ]] || run imsic-iommu 2 -machine virt,aia=aplic-imsic,iommu-sys=on -cpu rv64 "${pci[@]}" -device e1000,netdev=n0
  [[ $arch == riscv32 ]] || run imsic-iommu-pci 2 -machine virt,aia=aplic-imsic -cpu rv64 -device riscv-iommu-pci,addr=1e.0 "${pci[@]}" -device e1000,netdev=n0
  disks=1 msi=none
  run imsic-mmio 4 -machine virt,aia=aplic-imsic,aia-guests=1 -cpu rv64 "${mmio[@]}"
  # with ACPI and no device tree: the three kinds of controller; turned off by the SBI, without a status
  if [[ -r $uefi ]]; then
    efi=(-drive "if=pflash,unit=0,format=raw,readonly=on,file=$uefi"); done=0
    run uefi-acpi-mmio 2 -machine virt -cpu rv64 "${efi[@]}" "${mmio[@]}"
    disks=3
    run uefi-acpi-aplic 2 -machine virt,aia=aplic -cpu rv64 "${efi[@]}" "${pci[@]}" -device e1000,netdev=n0
    msi=imsic
    run uefi-acpi-imsic 4 -machine virt,aia=aplic-imsic -cpu rva23s64 "${efi[@]}" "${pci[@]}" -device e1000,netdev=n0
    # the IOMMU by the RIMT (QEMU 10.2)
    run uefi-acpi-iommu 2 -machine virt,aia=aplic-imsic,iommu-sys=on -cpu rv64 "${efi[@]}" "${pci[@]}" -device e1000,netdev=n0
    run uefi-acpi-iommu-pci 2 -machine virt,aia=aplic-imsic -cpu rv64 "${efi[@]}" -device riscv-iommu-pci,addr=1e.0 "${pci[@]}" -device e1000,netdev=n0
  fi ;;
riscv32)                        # (-cpu max takes about twice the time)
  disks=1 msi=none TIMEOUT=${TIMEOUT:-180}
  run sv32-1 1 -machine virt -cpu rv32,sstc=off "${mmio[@]}"
  run rv32-smp4 4 -machine virt -cpu rv32 "${mmio[@]}"
  mem=2G                        # (more RAM than the kernel maps)
  run max-2g-smp2 2 -machine virt -cpu max "${mmio[@]}"
  disks=3 mem=512M
  run pci-lines 2 -machine virt -cpu rv32 "${pci[@]}" -device e1000,netdev=n0
  run aplic-lines 2 -machine virt,aia=aplic -cpu rv32 "${pci[@]}" -device e1000,netdev=n0
  msi=imsic                     # (with Smstateen, QEMU 10.2.1 and its firmware leave a 32-bit kernel no way to the IMSIC: ticket 0167)
  run imsic 2 -machine virt,aia=aplic-imsic -cpu max,smstateen=off "${pci[@]}" -device e1000,netdev=n0 ;;
*) echo "archtest: no machines for $arch"; exit 1 ;;
esac
wait
bad=0
for n in "${names[@]}"; do cat "$work/$n/verdict"; grep -q "^archtest: $n ok" "$work/$n/verdict" || bad=1; done
[[ ${#names[@]} -gt 0 && $bad == 0 ]] && echo "archtest: ok"
[[ $bad == 0 ]]
