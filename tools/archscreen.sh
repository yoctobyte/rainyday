#!/usr/bin/env bash
# A port's screen: the console on a framebuffer, /dev/fb0, a virtio keyboard
# and tablet (kernel/arch/common/bootfb.c, dev/screen.c, dev/virtio_input.c).
#   tools/archscreen.sh ARCH [KERNEL]
# A shell on the screen's console (tty1) alone; the host types into the
# keyboard through QEMU's monitor, and what it typed answers on the serial
# line. The machine's screen is dumped and must show text; then fbtest.
# UEFI=1 (FIRMWARE=its code): the framebuffer is the firmware's (GOP), found by our stub.
# SHOT=FILE.ppm keeps the picture. Prints "archscreen: ok"; exits 1 unless all was as it should.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
arch=$1; kernel=${2:-$here/../kernel/build/gcc-$arch/Image}
payload=${RAINYDAY_ARCHES:-/scratch/rainyday}/$arch
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-archscreen.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
tty=ttyS0 cpu=() machine=virt more=(-semihosting-config enable=on,target=native)
case $arch in
  aarch64) tty=ttyAMA0; cpu=(-cpu cortex-a57) ;;
  armv7) tty=ttyAMA0; cpu=(-cpu cortex-a15) ;;
  loongarch64) cpu=(-cpu la464); more=() ;;
esac
[[ ${UEFI:-} == 1 ]] && more+=(-bios "${FIRMWARE:-/usr/share/qemu-efi-aarch64/QEMU_EFI.fd}")
export BUSYBOX_RUN="env -u QEMU_CPU qemu-${arch/%armv7/arm}"
ARCH=$arch "$here/arch-cc.sh" -O2 -w $([[ $arch == armv7 ]] && echo "-D_FILE_OFFSET_BITS=64 -include $here/ilp32-tests.h") -o "$work/fbtest" "$here/../user/fbtest.c" || exit 1
cat > "$work/init" <<EOF
#!/bin/ash
mount -t sysfs sysfs /sys 2>/dev/null
cat /proc/bus/input/devices | grep Name
echo SCREEN-READY
setsid sh -c 'exec sh -i <>/dev/tty1 >&0 2>&1'
echo SCREEN-SHELL-ENDED
/bin/fbtest
echo SCREEN-DONE
EOF
"$here/mkroot-busybox.sh" "$work/u.cpio" "$payload/busybox" "$work/init" "bin/fbtest=$work/fbtest" > /dev/null || exit 1
timeout -k 5 "${TIMEOUT:-90}" nice "qemu-system-${arch/%armv7/arm}" -machine "$machine" "${cpu[@]}" -m 512M "${more[@]}" -vga none -device ramfb \
  -device virtio-keyboard-pci -device virtio-tablet-pci -global virtio-mmio.force-legacy=false \
  -kernel "$kernel" -initrd "$work/u.cpio" -append "tty=$tty" -display none -no-reboot \
  -serial "file:$work/console" -monitor "unix:$work/mon,server=on,wait=off" ${QEMU_EXTRA:-} > "$work/qemu" 2>&1 &
qemu=$!
python3 -I - "$work" "$tty" <<'EOF'
import os, socket, sys, time
work, tty = sys.argv[1:]
end = time.time() + 75
def console(): 
    try: return open(work + '/console', 'rb').read()
    except OSError: return b''
def wait(what):
    while what not in console():
        if time.time() > end: sys.exit('archscreen: FAIL never ' + what.decode())
        time.sleep(0.2)
wait(b'SCREEN-READY')
time.sleep(1)
s = socket.socket(socket.AF_UNIX); s.connect(work + '/mon')
names = {' ': 'spc', '-': 'minus', '/': 'slash', '>': 'shift-dot', '$': 'shift-4', '(': 'shift-9', ')': 'shift-0', '*': 'shift-8', '\n': 'ret', '=': 'equal'}
def type_(t):
    for c in t:
        k = names.get(c) or ('shift-' + c.lower() if c.isupper() else c)
        s.sendall(b'sendkey ' + k.encode() + b' 20\n'); time.sleep(0.06)
type_('echo KEYS-$((6*7)) > /dev/%s\n' % tty)
wait(b'KEYS-42')
s.sendall(b'screendump ' + work.encode() + b'/screen.ppm\n')
time.sleep(2)
type_('exit\n')
wait(b'SCREEN-DONE')
EOF
bad=$?
wait "$qemu"
tr -d '\r' < "$work/console" | grep -aE "${SHOW:-screen:|input:|^N:|KEYS|fbtest|panic|trap}"
grep -aq '^fbtest: ok' "$work/console" && ! grep -aq 'fbtest: ok (no framebuffer' "$work/console" || { echo "archscreen: FAIL fbtest"; bad=1; }
[[ -n ${SHOT:-} ]] && cp "$work/screen.ppm" "$SHOT"
python3 -I - "$work/screen.ppm" <<'EOF' || bad=1
import sys
d = open(sys.argv[1], 'rb').read()
w, h = map(int, d.split(b'\n', 3)[1].split())
p = d.split(b'\n', 3)[3]
lit = sum(1 for i in range(0, len(p), 3) if p[i] > 100)
rows = sum(1 for y in range(h) if any(p[y * w * 3 + 3 * x] > 100 for x in range(w)))
print('archscreen: %dx%d, %d pixels lit in %d lines' % (w, h, lit, rows))
sys.exit(0 if w >= 640 and 2000 < lit < w * h // 3 and rows > 40 else 'archscreen: FAIL no text on the screen')
EOF
[[ $bad == 0 ]] && echo "archscreen: ok"
exit $bad
