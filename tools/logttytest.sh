#!/usr/bin/env bash
# The kernel log on a USB serial port (ticket 0147): rainyday.logtty=ttyUSB0,
# QEMU's usb-serial (an FTDI bridge) on xHCI, served by rumpusb and usbhid -b
# as /dev/ttyUSB0; its other end a file here. Checks: the boot's lines from
# 0.000000 on arrive (the log replayed), CR LF ended, without "<p>"; a line
# written to /dev/kmsg later arrives; QMP unplugs the bridge, a line is
# written while it is out, QMP plugs it in again: that line arrives too
# (the place in the log kept across the replug), and one written after.
# Take the VM lock around it.
#   tools/logttytest.sh KERNEL.elf [BUSYBOX [RUMPUSB [USBHID]]]
#   KEEP=1 keep the work directory (console log in it)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "$1")
bb=${2:-${BB:-${RAINYDAY_PAYLOAD:-$HOME/rainyday-payload}/busybox-pxx53fd}}
ru=${3:-$here/../drivers/build/rumpusb} uh=${4:-$here/../drivers/build/usbhid}
work=$(mktemp -d "${TMPDIR:-/tmp}/logttytest.XXXXXX")
[[ ${KEEP:-} == 1 ]] && echo "logttytest: work in $work" || trap 'chmod -R u+rwX "$work"; rm -rf -- "${work:?}"' EXIT
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run
mount -t proc proc /proc
mount -t sysfs sys /sys
/bin/rumpusb > /tmp/ru.log 2>&1 &
i=0; while [ $i -lt 150 ] && ! grep -q "serving /run/rumpusb.sock" /tmp/ru.log; do usleep 100000; i=$((i+1)); done
/bin/usbhid -b > /tmp/uh.log 2>&1 &
waitfor() {                             # waitfor present|absent
  i=0; while [ $i -lt 150 ]; do
    if [ "$1" = present ]; then [ -c /dev/ttyUSB0 ] && return 0; else [ -c /dev/ttyUSB0 ] || return 0; fi
    usleep 100000; i=$((i+1)); done
  echo "logtty: /dev/ttyUSB0 never $1"; return 1
}
waitfor present && echo "logtty: ttyUSB0 up"
sleep 1
echo "<6>logttytest: marker one" > /dev/kmsg
echo "LOGTTY-READY-1"
waitfor absent && echo "logtty: ttyUSB0 gone"
echo "<6>logttytest: marker two, written while unplugged" > /dev/kmsg
echo "LOGTTY-READY-2"
waitfor present && echo "logtty: ttyUSB0 back"
sleep 1
echo "<6>logttytest: marker three" > /dev/kmsg
sleep 2
sed 's/^/logtty: rumpusb: /' /tmp/ru.log | tail -n 15
sed 's/^/logtty: usbhid: /' /tmp/uh.log | tail -n 15
echo LOGTTY-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/rumpusb=$ru" "bin/usbhid=$uh" >/dev/null || exit 1
: > "$work/ser.out"
timeout 150 qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -machine q35 -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -qmp "unix:$work/qmp,server,nowait" \
  -device "qemu-xhci,id=hc,p2=8,p3=8" \
  -chardev "file,id=ser,path=$work/ser.out" -device usb-serial,bus=hc.0,chardev=ser,id=serdev \
  -append "vfio-pci.ids=1b36:000d rainyday.logtty=ttyUSB0" </dev/null >/dev/null 2>"$work/qemu.err" &
qpid=$!
python3 -I - "$work" <<'PYEOF'
import socket, sys, time, json
w = sys.argv[1]
def has(name, what):
    try: return what in open(w + '/' + name, 'rb').read()
    except FileNotFoundError: return False
def wait(name, what, secs):
    for _ in range(secs * 10):
        if has(name, what): return True
        time.sleep(0.1)
    return False
for _ in range(100):
    try:
        s = socket.socket(socket.AF_UNIX); s.connect(w + '/qmp'); break
    except OSError: time.sleep(0.1)
f = s.makefile('rw')
f.readline()
def qmp(cmd, **a):
    f.write(json.dumps({'execute': cmd, 'arguments': a}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
qmp('qmp_capabilities')
if not wait('console', b'LOGTTY-READY-1', 90): print('logttytest: the guest never got ready'); sys.exit()
if not wait('ser.out', b'marker one', 10): print('logttytest: (marker one not on the port before the unplug)')
qmp('device_del', id='serdev')
if not wait('console', b'LOGTTY-READY-2', 30): print('logttytest: the unplug was not seen'); sys.exit()
print('logttytest: replug:', qmp('device_add', driver='usb-serial', bus='hc.0', chardev='ser', id='serdev'))
wait('console', b'LOGTTY-DONE', 40)
PYEOF
wait $qpid 2>/dev/null
grep -a "^logtty" "$work/console"
out=$work/ser.out fail=0
check() { if "$@"; then :; else fail=1; fi; }
say() { echo "logttytest: $1"; }
if grep -aq "^\[    0\.000000\] " "$out"; then say "the boot's first lines arrived (0.000000)"; else say "FAIL no 0.000000 line on the port"; fail=1; fi
for m in "marker one" "marker two, written while unplugged" "marker three"; do
  if grep -aq "logttytest: $m" "$out"; then say "'$m' arrived"; else say "FAIL '$m' not on the port"; fail=1; fi
done
n1=$(grep -ac "logttytest: marker two" "$out")
[[ $n1 -le 1 ]] || { say "FAIL marker two came $n1 times"; fail=1; }
if grep -aq '^<[0-9]' "$out"; then say "FAIL a line with its <p> on the port"; fail=1; fi
lf=$(tr -cd '\n' < "$out" | wc -c); crlf=$(grep -ac $'\r$' "$out")
[[ $lf -gt 0 && $crlf -eq $lf ]] && say "$lf lines, each CR LF" || { say "FAIL $crlf of $lf lines CR LF"; fail=1; }
grep -aq "bytes of the log lost" "$out" && say "(the port said: $(grep -ao '[0-9]* bytes of the log lost' "$out" | head -1))"
if grep -aq "panic" "$work/console"; then say "FAIL the kernel panicked"; grep -a -A8 "panic\|trap" "$work/console" | head -12; fail=1; fi
[[ $fail == 0 ]] && echo "logttytest: ok" || { echo "logttytest: FAIL"; tail -n 20 "$work/console"; }
exit $fail
