#!/usr/bin/env bash
# The licence-failsafe boot's kernel side (ticket 0179): the pc kernel on
# the shipped binaries alone (BusyBox and usbhid; no firmware, no drmhost,
# no gpud, nothing built), with rainyday.graphics=safe on its line. One
# boot in QEMU (q35) has:
#   the screen the loader gave (the kernel's "screen:" line; -kernel's
#   multiboot gives VGA text, UEFI's a framebuffer)
#   a USB keyboard on an xHCI, through usbhid: a key pressed (QMP) reaches
#   /dev/input
#   a USB stick through usbhid and nbd: its file read, by md5
#   virtio-net, e1000e and e1000 built in: an address on each (virtio's set
#   by ip=, the others by udhcpc) and a file fetched through each
#   tools/failsafetest.sh KERNEL.elf BUSYBOX     (make -C drivers first)
#   GRUB_DIR=.../x86_64-efi  GRUB's UEFI modules, where none are installed
#   BOOT=multiboot  QEMU's -kernel (no screen) instead of a GRUB ISO under OVMF
#   DRIVERS=build-pxx  usbhid as pxx built it; KEEP=1 keeps the work directory
# Prints "failsafetest: PASS" last, or what is missing and FAIL.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2
drv=$here/../drivers/${DRIVERS:-build}/usbhid
[[ -f $drv && -x $drv ]] || { echo "failsafetest: no $drv (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-fs.XXXXXX")
mkdir -p "$work/www" "$work/fs"
head -c 300000 /dev/urandom > "$work/www/blob"
sum=$(md5sum < "$work/www/blob" | cut -d' ' -f1)
head -c 200000 /dev/urandom > "$work/fs/file"
stick_sum=$(md5sum < "$work/fs/file" | cut -d' ' -f1)
truncate -s 32M "$work/stick.img"
mke2fs -q -F -t ext2 -d "$work/fs" "$work/stick.img" >/dev/null
port=$((20000 + RANDOM % 20000))
python3 -m http.server "$port" --bind 127.0.0.1 --directory "$work/www" > "$work/http.log" 2>&1 &
http=$!
trap 'kill $http 2>/dev/null; [[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/dhcp.sh" <<'EOF'
#!/bin/sh
case $1 in
  bound|renew) ip addr add "$ip/${mask:-24}" dev "$interface" && echo "fs: $interface got $ip" ;;
esac
EOF
cat > "$work/run.sh" <<EOF
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /mnt
mount -t proc proc /proc
mount -t sysfs sys /sys
ip link set lo up
/bin/usbhid &
D=\$!
i=0; while [ ! -e /dev/nbd0 ] || [ "\$(blockdev --getsize64 /dev/nbd0 2>/dev/null)" = 0 ]; do
  [ \$i -ge 100 ] && break; usleep 100000; i=\$((i+1)); done
mount -t ext2 -o ro /dev/nbd0 /mnt && echo "fs: stick \$(md5sum < /mnt/file | cut -d' ' -f1)"
umount /mnt
R=
for e in /dev/input/event*; do
  [ -e "\$e" ] || continue
  (timeout 20 dd if=\$e bs=24 count=1 2>/dev/null | wc -c | sed "s|^ *|fs: key on \$e: |") &
  R="\$R \$!"
done
usleep 300000
echo "fs: press a key"
for p in \$R; do wait \$p; done
usleep 500000
for i in eth1 eth2; do
  ip link set \$i up
  udhcpc -i \$i -n -q -t 5 -s /bin/dhcp.sh 2>&1 | grep "^fs:"
done
ip -o -4 addr | sed 's/^/fs: addr /'
for gw in 10.0.2.2 10.0.3.2 10.0.4.2; do
  wget -q -O /tmp/b http://\$gw:$port/blob && echo "fs: via \$gw \$(md5sum < /tmp/b | cut -d' ' -f1)"
  rm -f /tmp/b
done
kill \$D; wait \$D
echo FS-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh" "$work/dhcp.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/dhcp.sh=$work/dhcp.sh" "bin/usbhid=$drv" >/dev/null
cmdline="rainyday.graphics=safe vfio-pci.ids=1b36:000d ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off"
if [[ ${BOOT:-uefi} == uefi ]]; then        # (as the failsafe entry boots: a UEFI loader's framebuffer)
  [[ -n ${GRUB_DIR:-} || -e /usr/lib/grub/x86_64-efi/moddep.lst ]] ||
    { echo "failsafetest: no GRUB for UEFI here (grub-efi-amd64-bin; or GRUB_DIR=.../x86_64-efi)"; exit 1; }
  "$here/mkiso.sh" "$kernel" "$work/root.cpio" "$work/fs.iso" "$cmdline" >/dev/null || exit 1
  cp /usr/share/OVMF/OVMF_VARS_4M.fd "$work/vars.fd"
  boot=(-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd
        -drive if=pflash,format=raw,file="$work/vars.fd" -cdrom "$work/fs.iso")
else
  boot=(-kernel "$kernel" -initrd "$work/root.cpio" -append "$cmdline")
fi
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 512M "${boot[@]}" \
  -serial "file:$work/console" -display none -no-reboot \
  -qmp "unix:$work/qmp,server,nowait" \
  -device qemu-xhci,id=hc -device usb-kbd,bus=hc.0,id=kbd \
  -drive if=none,id=stick,format=raw,file="$work/stick.img" -device usb-storage,bus=hc.0,drive=stick \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0 \
  -netdev user,id=n1,net=10.0.3.0/24 -device e1000e,netdev=n1 \
  -netdev user,id=n2,net=10.0.4.0/24 -device e1000,netdev=n2 \
  </dev/null >/dev/null 2>&1 &
qemu=$!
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
else:
    sys.exit(0)
f = s.makefile('rw')
f.readline()
def cmd(c, **a):
    f.write(json.dumps({'execute': c, 'arguments': a} if a else {'execute': c}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
cmd('qmp_capabilities')
for _ in range(900):
    if b'fs: press a key' in log() or b'FS-DONE' in log(): break
    time.sleep(0.1)
for _ in range(20):                      # (until one reader has its event)
    if b'fs: key on' in log() or b'FS-DONE' in log(): break
    cmd('send-key', keys=[{'type': 'qcode', 'data': 'a'}])
    time.sleep(0.5)
EOP
wait $qemu
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a 'fs:\|^rainyday: screen' "$c"
ok=1
[[ ${BOOT:-uefi} != uefi ]] || grep -aq '^rainyday: screen: [0-9]*x[0-9]*, [0-9]* bits' "$c" ||
  { echo "failsafetest: no framebuffer from the loader"; ok=0; }
grep -aq "^fs: stick $stick_sum\$" "$c" || { echo "failsafetest: the USB stick's file not read right"; ok=0; }
grep -aq 'fs: key on /dev/input/event[0-9]*: 24$' "$c" || { echo "failsafetest: no key from the USB keyboard"; ok=0; }
for i in eth1 eth2; do
  grep -aq "^fs: $i got " "$c" || { echo "failsafetest: no DHCP address on $i"; ok=0; }
done
for gw in 10.0.2.2 10.0.3.2 10.0.4.2; do
  grep -aq "^fs: via $gw $sum\$" "$c" || { echo "failsafetest: no good fetch via $gw"; ok=0; }
done
grep -aq '^FS-DONE' "$c" || { echo "failsafetest: the run did not finish"; ok=0; }
if [[ $ok == 1 ]]; then echo "failsafetest: PASS"; else echo "failsafetest: FAIL"; exit 1; fi
