#!/usr/bin/env bash
# Rainyday: typing into the screen's console, from a USB keyboard (usbhid's
# uinput device: the console takes every keyboard's keys, as Linux's does)
# and from the PS/2 one. Booted from an ISO by GRUB, so that there is a
# screen (a framebuffer from the loader; -kernel gives none, and without a
# screen the console's keyboard is off). Two boots, each with one keyboard
# (QEMU's keys over QMP go to whichever it has): a USB one on an xHCI
# usbhid drives (no i8042 at all), then the PS/2 one. Each types "xy", a
# ctrl-U that clears them, "Ab1!" (shift) and return; the line is read
# from /dev/tty1.
#   tools/consoletest.sh KERNEL.elf BUSYBOX     prints "consoletest: PASS" or FAIL
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "${1:?usage: consoletest.sh KERNEL BUSYBOX}") bb=${2:?busybox}
drv=$here/../drivers/${DRIVERS:-build}/usbhid
[[ -x $drv ]] || { echo "consoletest: no $drv (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-con.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
cat > "$work/run.sh" <<'EOF'
#!/bin/ash
mount -t proc proc /proc
exec >/dev/ttyS0 2>&1
if grep -q "usbkbd=1" /proc/cmdline; then
  /bin/usbhid &
  t=0; while ! grep -q "QEMU USB Keyboard" /proc/bus/input/devices && [ $t -lt 100 ]; do sleep 0.1; t=$((t + 1)); done
  grep -q "QEMU USB Keyboard" /proc/bus/input/devices || echo "consoletest: no USB keyboard"
fi
echo CONSOLE-READY
read -r line < /dev/tty1
echo "consoletest: read [$line]"
echo CONSOLE-DONE
EOF
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/usbhid=$drv" >/dev/null
cat > "$work/keys.py" <<'EOP'
import socket, sys, time, json
w = sys.argv[1]
def log():
    try: return open(w + '/console', 'rb').read()
    except FileNotFoundError: return b''
for _ in range(100):
    try:
        s = socket.socket(socket.AF_UNIX); s.connect(w + '/qmp'); break
    except OSError: time.sleep(0.1)
f = s.makefile('rw'); f.readline()
def cmd(c, **a):
    f.write(json.dumps({'execute': c, 'arguments': a} if a else {'execute': c}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
def key(k, down):
    cmd('input-send-event', events=[{'type': 'key', 'data': {'down': down, 'key': {'type': 'qcode', 'data': k}}}])
    time.sleep(0.05)
def tap(*ks):                           # (the first ones held: modifiers)
    for k in ks: key(k, True)
    for k in reversed(ks): key(k, False)
cmd('qmp_capabilities')
for _ in range(900):
    if b'CONSOLE-READY' in log(): break
    time.sleep(0.1)
time.sleep(0.5)
for k in ('x', 'y'): tap(k)
tap('ctrl', 'u')                        # (the line so far: gone)
tap('shift', 'a'); tap('b'); tap('1'); tap('shift', '1')
import os
try: tap('ret')
except OSError: os._exit(0)             # (the line done, it ended before return's release)
for _ in range(100):
    if b'CONSOLE-DONE' in log(): break
    time.sleep(0.1)
try: cmd('quit')
except OSError: pass                    # (it ended by itself)
os._exit(0)                             # (no flush of a socket QEMU closed)
EOP
ok=1
for kb in usb ps2; do
  if [[ $kb == usb ]]; then
    cl="vfio-pci.ids=1b36:000d usbkbd=1"; dev=(-machine pc,i8042=off -device qemu-xhci,id=hc -device usb-kbd,bus=hc.0)
  else
    cl=""; dev=(-machine pc)
  fi
  "$here/mkiso.sh" "$kernel" "$work/root.cpio" "$work/con.iso" "$cl ${CMDLINE:-}" >/dev/null || exit 1
  rm -f "$work/console" "$work/qmp"
  timeout 120 qemu-system-x86_64 -enable-kvm -cpu host "${dev[@]}" -m 512M -cdrom "$work/con.iso" \
    -serial "file:$work/console" -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    -qmp "unix:$work/qmp,server,nowait" </dev/null >/dev/null 2>&1 &
  python3 -I "$work/keys.py" "$work"
  wait
  grep -a "consoletest\|panic" "$work/console" | sed "s/^/$kb: /"
  if grep -aq 'consoletest: read \[Ab1!\]' "$work/console"; then
    echo "consoletest $kb: ok"
  else
    echo "consoletest $kb: the keyboard did not type into the console"; ok=0
  fi
done
(( ok )) && echo "consoletest: PASS" || { echo "consoletest: FAIL"; exit 1; }
