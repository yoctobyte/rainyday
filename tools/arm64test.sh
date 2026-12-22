#!/usr/bin/env bash
# Rainyday on aarch64 (tickets 0167, 0168): Alpine's minirootfs, unmodified,
# as the initramfs on QEMU's virt; a script as /init goes through what a
# shell needs. On a Cortex-A57 (ARMv8.0, GICv2, one CPU) and on "max" from
# EL2 with four CPUs, PAN and a GICv3; then with PCI devices (virtio, NVMe,
# AHCI, e1000), by messages (GICv2m, ITS) and by
# interrupt lines, and a disk hot-added and pulled out (arm64hot.py).
#   tools/arm64test.sh [KERNEL-IMAGE]    (default kernel/build/gcc-aarch64/Image:
#       make -C kernel TOOLCHAIN=gcc PROFILE=aarch64)
# Needs tools/arm64-fetch.sh's files. "arm64test: ok" last.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:-$here/../kernel/build/gcc-aarch64/Image}
a64=${RAINYDAY_AARCH64:-/scratch/rainyday/aarch64}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-arm64.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/init" <<'EOF'
#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev 2>/dev/null
mount -t tmpfs tmp /tmp; cd /tmp
t() { if [ "$2" = "$3" ]; then echo "arm64: ok $1"; else echo "arm64: FAIL $1: got '$2', not '$3'"; fi; }
t machine "$(uname -m)" aarch64
t release "$(. /etc/os-release; echo $ID)" alpine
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
s=$(date +%s); sleep 2; e=$(($(date +%s) - s)); t "two seconds" "$([ $e -ge 2 ] && [ $e -le 4 ] && echo yes)" yes
t "the date" "$([ "$(date +%Y)" -ge 2026 ] && echo yes)" yes
ip link set eth0 up 2>/dev/null
t "the network" "$(ping -c 1 -W 3 10.0.2.2 | grep -c 'bytes from')" 1
for d in vda nvme0n1 sda; do
  [ -e /sys/block/$d ] || continue
  echo "cold: $(sha256sum < /dev/$d)"        # (the host compares these with its images)
  echo "on $d" > /dev/$d; sync; t "the disk $d" "$(dd if=/dev/$d bs=512 count=1 2>/dev/null | head -1)" "on $d"
  dd if=/tmp/big of=/dev/$d bs=64k count=15 conv=fsync 2>/dev/null
  t "$d: 960 KiB there and back" "$(dd if=/dev/$d bs=64k count=15 2>/dev/null | sha256sum)" "$(head -c 983040 /tmp/big | sha256sum)"
  echo "written: $(sha256sum < /dev/$d)"
  t "$d's size" "$(cat /sys/block/$d/size)" 2048
done
t disks "$(ls /sys/block | grep -cE '^(vda|nvme0n1|sda)$')" "$(sed 's/.*disks=\([0-9]*\).*/\1/' /proc/cmdline)"
cat /proc/interrupts
# messages arrive as what this machine has for them (a v2m frame's: from 80 on; LPIs)
want=$(sed 's/.*msi=\([a-z0-9]*\).*/\1/' /proc/cmdline)
case $want in v2m) r='^ *(8[0-9]|9[0-9]|1[0-9][0-9]):' ;; its) r='^819[2-9]:|^82[0-9][0-9]:' ;; none) r= ;; *) r=; t "msi=" "$want" "v2m, its or none" ;; esac
if [ -n "$r" ]; then
  t "message interrupts: 3 disks' or more" "$([ "$(grep -cE "$r" /proc/interrupts)" -ge 3 ] && echo yes)" yes
  # a disk put in a slot, read, pulled out, twice (the host does it at these words)
  for i in 1 2; do
    echo "HOT-ADD $i"; n=0; while [ ! -e /dev/vdb ] && [ $n -lt 100 ]; do sleep 0.1; n=$((n + 1)); done
    t "hot-added $i" "$(sha256sum < /dev/vdb)" "$(sed 's/.*hot=\([0-9a-f]*\).*/\1  -/' /proc/cmdline)"
    grep -E "$r" /proc/interrupts
    echo "HOT-DEL $i"; n=0; while [ -e /dev/vdb ] && [ $n -lt 200 ]; do sleep 0.1; n=$((n + 1)); done
    t "pulled out $i" "$([ -e /dev/vdb ] || echo gone)" gone
    sleep 1
  done
fi
t cpus "$(grep -c ^processor /proc/cpuinfo)" "$(sed 's/.*cpus=\([0-9]*\).*/\1/' /proc/cmdline)"
echo ARM64-DONE
EOF
chmod +x "$work/init"
"$here/mkcpio.py" "$work/r.cpio" "=$a64/root/" "init=$work/init" || exit 1
bad=0
run() {                         # run NAME CPUS QEMU-ARGS...
  local name=$1 n=$2 log=$work/$1.log rc; shift 2
  for i in 0 1 2; do head -c 1048576 /dev/urandom > "$work/disk$i"; done
  local seeded; seeded=$(cd "$work" && for ((i = 0; i < disks; i++)); do sha256sum < "disk$i"; done | sort)
  head -c 1048576 /dev/urandom > "$work/hot"
  : > "$log"; rm -f "$work/qmp"
  [[ $msi == none ]] || "$here/arm64hot.py" "$work/qmp" "$log" "$work/hot" &
  timeout -k 5 "${TIMEOUT:-60}" nice qemu-system-aarch64 "$@" -smp "$n" -m 512M -display none -no-reboot -qmp "unix:$work/qmp,server=on,wait=off" -serial stdio \
    -semihosting-config enable=on,target=native -global virtio-mmio.force-legacy=false \
    -netdev user,id=n0 -drive "file=$work/disk0,format=raw,if=none,id=d0" \
    -kernel "$kernel" -initrd "$work/r.cpio" -append "uaccess.strict=1 kmalloc.poison=1 cpus=$n disks=$disks msi=$msi hot=$(sha256sum < "$work/hot" | cut -d" " -f1)" < /dev/null > "$log" 2>&1
  rc=$?
  # what the guest read before it wrote is what was there; what it wrote is there now
  local cold written now
  cold=$(tr -d '\r' < "$log" | sed -n 's/^cold: //p' | sort)
  written=$(tr -d '\r' < "$log" | sed -n 's/^written: //p' | sort)
  now=$(cd "$work" && for ((i = 0; i < disks; i++)); do sha256sum < "disk$i"; done | sort)
  [[ $cold == "$seeded" ]] || echo "arm64: FAIL the disks read otherwise than the host wrote them" >> "$log"
  [[ $written == "$now" && $now != "$seeded" ]] || echo "arm64: FAIL the host's images are not what was written" >> "$log"
  if grep -aq ARM64-DONE "$log" && ! grep -aqE 'arm64: FAIL|panic|outside uaccess' "$log" && [[ $rc == 33 ]]; then
    echo "arm64test: $name ok ($(grep -ac 'arm64: ok' "$log") checks)"
  else
    echo "arm64test: $name FAIL (QEMU's status $rc)"
    grep -aE 'arm64: FAIL|panic|trap|uaccess|rainyday: pid' "$log" | head -20; tail -5 "$log"
    bad=1
  fi
}
mmio=(-device virtio-net-device,netdev=n0 -device virtio-blk-device,drive=d0)
disks=1 msi=none
run cortex-a57 1 -machine virt -cpu cortex-a57 "${mmio[@]}"
run max-el2-gicv3-smp4 4 -machine virt,virtualization=on,gic-version=3 -cpu max "${mmio[@]}"
# PCI: each device on the root bus or behind a port of its own; MSI by the
# GICv2m frame, by a GICv3's ITS, then their interrupt lines
pci=(-device pcie-root-port,id=p1,chassis=1 -device pcie-root-port,id=p2,chassis=2 -device pcie-root-port,id=p3,chassis=3
     -device pcie-root-port,id=p4,chassis=4
     -device virtio-blk-pci,drive=d0,bus=p1
     -drive "file=$work/disk1,format=raw,if=none,id=d1" -device nvme,serial=1,drive=d1,bus=p2
     -drive "file=$work/disk2,format=raw,if=none,id=d2" -device ich9-ahci,id=sata -device ide-hd,drive=d2,bus=sata.0)
disks=3 msi=v2m
run pci-msi 2 -machine virt -cpu cortex-a57 "${pci[@]}" -device e1000,netdev=n0
msi=its
run pci-its 2 -machine virt,gic-version=3 -cpu max "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3
msi=none
run pci-lines 2 -machine virt,gic-version=3,its=off -cpu max "${pci[@]}" -device virtio-net-pci,netdev=n0,bus=p3
[[ $bad == 0 ]] && echo "arm64test: ok"
exit $bad
