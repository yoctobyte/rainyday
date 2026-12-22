#!/usr/bin/env bash
# Rainyday USB storage check: drivers/usbhid drives QEMU's xHCI through the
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
#   CARD=1            a card reader instead (usb-bot): unit 0 the disk, unit 1
#                     an empty CD drive; a disc is put in (it comes as a
#                     read-only disk, its bytes right) and taken out (it goes)
#   DISC_MB=4482      CARD=1's disc that big (default 4 MiB; 4482: a DVD's 4.7 GB,
#                     sparse but for a stamp each 64 MiB: md5 the whole of it)
#   IOMMU=1|ir        q35 with an Intel IOMMU (ir: interrupt remapping too)
#   LINUX=VMLINUZ:MODULES  boot Linux instead (KERNEL.elf ignored), with the
#                     modules of that kernel (lib/modules/VERSION): the xHCI
#                     given to vfio-pci (IOMMU, interrupt remapping), nbd, ext2
#   HC=uhci           UHCI instead (QEMU's piix3-usb-uhci: USB 1.1, full speed)
#   HC=ohci           OHCI instead (QEMU's pci-ohci: USB 1.1, full speed)
#   HC=ehci           an EHCI controller instead (QEMU's usb-ehci: USB 2.0;
#                     HC=ich9: Intel's, ich9-usb-ehci1)
#   KEEP=1            keep the work directory
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1") bb=$2
drv=$here/../drivers/${DRIVERS:-build}/usbhid
[[ -f $drv && -x $drv ]] || { echo "usbstoragetest: no $drv (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-ust.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
# the stick: partition 1 from 1 MiB to the end, ext2 with one file
mkdir -p "$work/fs"
echo "hello from a USB stick" > "$work/fs/hello.txt"
truncate -s 64M "$work/stick.img"
echo 'start=2048, type=83' | sfdisk -q "$work/stick.img" >/dev/null
mke2fs -q -F -t ext2 -b 1024 -d "$work/fs" -E offset=1048576 "$work/stick.img" 63M >/dev/null
# the disc: 4 MiB of known bytes
disc_mb=${DISC_MB:-4}
if (( disc_mb <= 4 )); then
  python3 -I -c 'import sys; open(sys.argv[1], "wb").write(bytes((i * 7 + (i >> 11)) & 255 for i in range(4 << 20)))' "$work/disc.img"
else
  python3 -I -c 'import sys
f = open(sys.argv[1], "wb"); n = int(sys.argv[2]) << 20; f.truncate(n)
for k in range(0, n, 64 << 20): f.seek(k); f.write(b"DISC %d" % k)' "$work/disc.img" "$disc_mb"
fi
disc_bytes=$(( disc_mb << 20 ))
slow=$(( disc_mb / 8 ))                 # (seconds more: the disc read whole through USB, md5'd)
disc_md5=$(md5sum < "$work/disc.img" | cut -d' ' -f1)
extra=()
if [[ -n ${LINUX:-} ]]; then
  kernel=$(realpath "${LINUX%%:*}") mods=${LINUX#*:}
  mkdir -p "$work/mod"
  for m in virt/lib/irqbypass drivers/vfio/vfio drivers/vfio/vfio_iommu_type1 drivers/vfio/pci/vfio-pci-core \
           drivers/vfio/pci/vfio-pci drivers/input/misc/uinput drivers/input/evdev drivers/block/nbd fs/mbcache fs/ext2/ext2; do
    f=$(ls "$mods/kernel/$m".ko* | head -1)
    case $f in *.gz) gzip -dc "$f" ;; *.zst) zstd -dcq "$f" ;; *.xz) xz -dc "$f" ;; *) cat "$f" ;; esac > "$work/mod/${m##*/}.ko"
    extra+=("mod/${m##*/}.ko=$work/mod/${m##*/}.ko")
  done
  IOMMU=ir
fi
cat > "$work/run.sh" <<'EOF'
#!/bin/ash
cd /
if [ -e /mod/vfio.ko ]; then            # Linux: its devices, modules, and the xHCI given to vfio-pci
  mkdir -p /dev /sys
  mount -t devtmpfs dev /dev
  exec </dev/console >/dev/console 2>&1
  mount -t proc proc /proc
  mount -t sysfs sys /sys
  for m in irqbypass vfio vfio_iommu_type1 vfio-pci-core vfio-pci uinput evdev nbd mbcache ext2; do insmod /mod/$m.ko; done
  echo 1b36 000d > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 8086 24cd > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 8086 7020 > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 106b 003f > /sys/bus/pci/drivers/vfio-pci/new_id
  echo 8086 293a > /sys/bus/pci/drivers/vfio-pci/new_id
  echo "ust: Linux $(uname -r), $(ls /dev/vfio | tr '\n' ' ')"
fi
mkdir -p /mnt
/bin/usbhid -v DRIVER-ARGS &
D=$!
i=0; while [ ! -e /dev/nbd0p1 ] && [ $i -lt 100 ]; do usleep 100000; i=$((i+1)); done
echo "ust: nbd0 is $(blockdev --getsize64 /dev/nbd0) bytes, nbd0p1 $(blockdev --getsize64 /dev/nbd0p1)"
mount -t ext2 /dev/nbd0p1 /mnt && echo "ust: mounted"
echo "ust: read: $(cat /mnt/hello.txt)"
dd if=/dev/urandom of=/tmp/big bs=4096 count=256 2>/dev/null
echo "ust: big md5 $(md5sum < /tmp/big | cut -d' ' -f1)"
cp /tmp/big /mnt/big && sync && umount /mnt && echo "ust: written"
mount -t ext2 /dev/nbd0p1 /mnt && cmp /tmp/big /mnt/big && echo "ust: read back the same"
umount /mnt
if [ "CARD-MODE" = 1 ]; then
  echo "ust: insert the disc"
  i=0; while [ "$(blockdev --getsize64 /dev/nbd1 2>/dev/null)" != DISC-BYTES ] && [ $i -lt 100 ]; do usleep 100000; i=$((i+1)); done
  echo "ust: disc nbd1 $(blockdev --getsize64 /dev/nbd1) bytes, ro $(blockdev --getro /dev/nbd1), md5 $(md5sum < /dev/nbd1 | cut -d' ' -f1)"
  echo "ust: eject it"
  i=0; while [ "$(blockdev --getsize64 /dev/nbd1)" != 0 ] && [ $i -lt 100 ]; do usleep 100000; i=$((i+1)); done
  echo "ust: disc out, nbd1 $(blockdev --getsize64 /dev/nbd1) bytes"
fi
echo "ust: pull it out"
# the disk empties at once; its partition goes then too (Rainyday), or at the
# next open of the disk (Linux, which rescans partitions lazily)
i=0; while [ "$(blockdev --getsize64 /dev/nbd0)" != 0 ] && [ $i -lt 100 ]; do usleep 100000; i=$((i+1)); done
s=$(blockdev --getsize64 /dev/nbd0)
[ -e /dev/nbd0p1 ] || echo "ust: nbd0p1 gone, nbd0 is $s bytes"
kill $D
wait $D
echo "ust: driver stopped ($?)"
echo UST-DONE
[ -e /mod/vfio.ko ] && poweroff -f
EOF
sed -i "s/DRIVER-ARGS/${DRIVER_ARGS:-}/; s/CARD-MODE/${CARD:-}/; s/DISC-BYTES/$disc_bytes/" "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/usbhid=$drv" "${extra[@]}" >/dev/null
hc=(-device qemu-xhci,id=hc)
[[ ${HC:-} == ehci ]] && hc=(-device usb-ehci,id=hc)
[[ ${HC:-} == uhci ]] && hc=(-device piix3-usb-uhci,id=hc)
[[ ${HC:-} == ohci ]] && hc=(-device pci-ohci,id=hc)
[[ ${HC:-} == ich9 ]] && hc=(-device ich9-usb-ehci1,id=hc)
stick=(-device usb-storage,bus=hc.0,drive=stick,id=ustick,logical_block_size="${BSIZE:-512}",physical_block_size="${BSIZE:-512}")
[[ -n ${CARD:-} ]] && stick=(-device usb-bot,bus=hc.0,id=ustick -device scsi-hd,bus=ustick.0,scsi-id=0,lun=0,drive=stick
                             -device scsi-cd,bus=ustick.0,scsi-id=0,lun=1,id=cd)
mem=512M; [[ -n ${LINUX:-} ]] && mem=1G     # (Linux unpacks the initramfs: room for it)
machine=(-machine pc)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35 -device intel-iommu,intremap=off)
[[ ${IOMMU:-} == ir ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
timeout $(( 150 + slow )) qemu-system-x86_64 -enable-kvm -cpu host "${machine[@]}" -kernel "$kernel" -m "$mem" \
  -serial "file:$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
  -qmp "unix:$work/qmp,server,nowait" -initrd "$work/root.cpio" \
  "${hc[@]}" -drive if=none,id=stick,format=raw,file="$work/stick.img" \
  "${stick[@]}" \
  -append "${LINUX:+console=ttyS0 intel_iommu=on quiet }vfio-pci.ids=1b36:000d,8086:24cd,8086:293a,8086:7020,106b:003f" </dev/null >/dev/null 2>&1 &
python3 -I - "$work" "$slow" <<'EOP'
import os
import socket, sys, time, json
w = sys.argv[1]
slow = int(sys.argv[2])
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
def wait_for(text, n=900):
    for _ in range(n):
        if text in log() or b'ust: pull it out' in log() or b'UST-DONE' in log(): return
        time.sleep(0.1)
wait_for(b'ust: insert the disc')
if b'ust: insert the disc' in log():
    print(cmd('blockdev-change-medium', id='cd', filename=w + '/disc.img', format='raw', **{'read-only-mode': 'read-only'}))
    wait_for(b'ust: eject it', 900 + 10 * slow)
    print(cmd('eject', id='cd', force=True))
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
# the 1 MiB file as it reached the stick (not the guest's cache): out of the image's ext2, its md5 the guest's
want=$(grep -a 'ust: big md5 ' "$c" | head -1 | tr -d '\r' | awk '{print $4}')
dd if="$work/stick.img" of="$work/part.img" bs=1M skip=1 status=none
debugfs -R "dump /big $work/big.host" "$work/part.img" >/dev/null 2>&1
got=$(md5sum < "$work/big.host" 2>/dev/null | cut -d' ' -f1)
echo "usbstoragetest: the stick's /big md5 ${got:-none}, the guest's ${want:-none}"
if [[ -n $want && $got == "$want" ]] && grep -aq 'ust: written' "$c" &&
   grep -aq 'ust: read: hello from a USB stick' "$c" && grep -aq 'ust: read back the same' "$c" \
   && grep -aq 'ust: nbd0p1 gone, nbd0 is 0 bytes' "$c" && grep -aq 'driver stopped (0)' "$c" \
   && { [[ -z ${CARD:-} ]] || { grep -aq "ust: disc nbd1 $disc_bytes bytes, ro 1, md5 $disc_md5" "$c" &&
                                grep -aq 'ust: disc out, nbd1 0 bytes' "$c"; }; }; then
  echo "usbstoragetest: PASS"
else
  for w in 'ust: written' 'ust: read: hello from a USB stick' 'ust: read back the same' \
           'ust: nbd0p1 gone, nbd0 is 0 bytes' 'driver stopped (0)'; do
    grep -aq "$w" "$c" || echo "usbstoragetest: missing: $w"
  done
  grep -a 'ust:\|rainyday:\|usbhid:' "$c" | tail -8
  echo "usbstoragetest: FAIL"; exit 1
fi
