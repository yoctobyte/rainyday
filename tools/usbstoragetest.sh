#!/usr/bin/env bash
# Gibux USB storage check: drivers/usbhid drives QEMU's xHCI through the
# device gate with a usb-storage stick on it (64 MiB: an MBR, one ext2
# partition holding hello.txt). The stick becomes /dev/nbd0 through
# nbdkeeper; nbd0p1 is mounted, hello.txt read, 1 MiB written and read
# back after a remount; then the stick is pulled out (QMP device_del) and
# the disk goes; then the driver is stopped.
#   tools/usbstoragetest.sh KERNEL.elf BUSYBOX
# make -C drivers first. BUSYBOX needs mount, md5sum, dd, cmp.
#   DRIVER_ARGS=...   more for usbhid (e.g. -u 150: as uid 150, under seccomp)
#   DRIVERS=build-pxx the driver as pxx built it
#   BSIZE=4096        the stick's logical blocks (QEMU's logical_block_size)
#   IOMMU=1|ir        q35 with an Intel IOMMU (ir: interrupt remapping too)
#   KEEP=1            keep the work directory
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") bb=$2
drv=$here/../drivers/${DRIVERS:-build}/usbhid
[[ -f $drv && -x $drv ]] || { echo "usbstoragetest: no $drv (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/gibux-ust.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
# the stick: partition 1 from 1 MiB to the end, ext2 with one file
mkdir -p "$work/fs"
echo "hello from a USB stick" > "$work/fs/hello.txt"
truncate -s 64M "$work/stick.img"
echo 'start=2048, type=83' | sfdisk -q "$work/stick.img" >/dev/null
mke2fs -q -F -t ext2 -b 1024 -d "$work/fs" -E offset=1048576 "$work/stick.img" 63M >/dev/null
cat > "$work/run.sh" <<'EOF'
#!/bin/ash
cd /
mkdir -p /mnt
/bin/usbhid -v DRIVER-ARGS &
D=$!
i=0; while [ ! -e /dev/nbd0p1 ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done
echo "ust: nbd0 is $(blockdev --getsize64 /dev/nbd0) bytes, nbd0p1 $(blockdev --getsize64 /dev/nbd0p1)"
mount -t ext2 /dev/nbd0p1 /mnt && echo "ust: mounted"
echo "ust: read: $(cat /mnt/hello.txt)"
dd if=/dev/urandom of=/tmp/big bs=4096 count=256 2>/dev/null
cp /tmp/big /mnt/big && sync && umount /mnt && echo "ust: written"
mount -t ext2 /dev/nbd0p1 /mnt && cmp /tmp/big /mnt/big && echo "ust: read back the same"
umount /mnt
echo "ust: pull it out"
i=0; while [ -e /dev/nbd0p1 ] && [ $i -lt 100 ]; do sleep 0.1; i=$((i+1)); done
[ -e /dev/nbd0p1 ] || echo "ust: nbd0p1 gone, nbd0 is $(blockdev --getsize64 /dev/nbd0) bytes"
kill $D
wait $D
echo "ust: driver stopped ($?)"
echo UST-DONE
EOF
sed -i "s/DRIVER-ARGS/${DRIVER_ARGS:-}/" "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/usbhid=$drv" >/dev/null
machine=(-machine pc)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35 -device intel-iommu,intremap=off)
[[ ${IOMMU:-} == ir ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
timeout 150 qemu-system-x86_64 -enable-kvm -cpu host "${machine[@]}" -kernel "$kernel" -m 512M \
  -serial "file:$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -qmp "unix:$work/qmp,server,nowait" -initrd "$work/root.cpio" \
  -device qemu-xhci,id=xhci -drive if=none,id=stick,format=raw,file="$work/stick.img" \
  -device usb-storage,bus=xhci.0,drive=stick,id=ustick,logical_block_size="${BSIZE:-512}",physical_block_size="${BSIZE:-512}" \
  -append "vfio-pci.ids=1b36:000d" </dev/null >/dev/null 2>&1 &
python3 -I - "$work" <<'EOP'
import socket, sys, time, json
w = sys.argv[1]
def log():
    try: return open(w + '/console', 'rb').read()
    except FileNotFoundError: return b''
for _ in range(100):
    try:
        s = socket.socket(socket.AF_UNIX); s.connect(w + '/qmp'); break
    except OSError: time.sleep(0.1)
f = s.makefile('rw')
f.readline()
def cmd(c, **a):
    f.write(json.dumps({'execute': c, 'arguments': a} if a else {'execute': c}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
cmd('qmp_capabilities')
for _ in range(900):
    if b'ust: pull it out' in log() or b'UST-DONE' in log(): break
    time.sleep(0.1)
cmd('device_del', id='ustick')
for _ in range(300):
    if b'UST-DONE' in log(): break
    time.sleep(0.1)
cmd('quit')
EOP
wait
grep -aE 'usbhid|ust:|nbd|panic|trap|FAIL|UST-DONE' "$work/console" | grep -av '^/bin'
c=$work/console
if grep -aq 'ust: read: hello from a USB stick' "$c" && grep -aq 'ust: read back the same' "$c" \
   && grep -aq 'ust: nbd0p1 gone, nbd0 is 0 bytes' "$c" && grep -aq 'driver stopped (0)' "$c"; then
  echo "usbstoragetest: PASS"
else
  echo "usbstoragetest: FAIL"; exit 1
fi
