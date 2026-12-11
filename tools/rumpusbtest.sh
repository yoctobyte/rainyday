#!/usr/bin/env bash
# NetBSD's USB stack as a process (ticket 0080): drivers/rumpusb (a rump
# kernel with xhci, ehci, hubs) takes QEMU's USB controller through the
# device gate; NetBSD finds its root hub and what is plugged in (a keyboard,
# a tablet, a USB stick: no NetBSD driver for them in this kernel, so each is
# rumpusb's own rdusb, which lists its descriptors: their endpoints are the
# finding).
# With LIBUSB (drivers/libusb/build.sh's output directory), route A too:
# libusb's own examples, built with Rainyday's backend, reach those devices
# through rumpusb's socket: listdevs lists them, xusb talks to the stick
# (its strings: control transfers; SCSI INQUIRY, READ CAPACITY and a block
# read: bulk out and in).
# With LINUXUSB (stock libusb's listdevs and xusb, built for Linux), route
# B: the same through the kernel's usbfs (/dev/bus/usb, sysfs's
# bus/usb/devices), served by the same rumpusb over /dev/usb-host.
# Both: usbreset (drivers/libusb) resets the stick twice, and it still reads.
# USBHID=drivers/build/usbhid: the class drivers over usbfs (usbhid -b,
# ticket 0089): QMP types a key and moves the tablet (user/inputtest sees
# them), the stick is a disk (/dev/nbd0, its block 0 read), an FTDI bridge (usb-serial)
# is /dev/ttyUSB0 and a line goes each way (xHCI only: EHCI's ports are
# high speed), and all are let go when it stops.
# With LINUXUSB, hotplug (0082): QMP takes the stick out while its node is
# held open (node and sysfs gone, a read ENODEV), then puts one in.
#   tools/rumpusbtest.sh KERNEL.elf BUSYBOX [RUMPUSB [LIBUSB [LINUXUSB]]]
#   HC=xhci (qemu-xhci, 1b36:000d, default) | ehci (usb-ehci, 8086:24cd)
#   IOMMU=1   q35 with an Intel IOMMU: the driver confined to its own memory
#   KEEP=1    keep the work directory (console log in it)
#   XPORTS=   (empty) qemu-xhci's 4 ports, so QEMU adds its hub (default 8: none)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$1 bb=$2 ru=${3:-$here/../drivers/build/rumpusb} lu=${4:-} ku=${5:-}
hc=${HC:-xhci}
case $hc in
  # (8 ports each: all on the root hub. XPORTS= (empty): QEMU's 4, so it
  #  adds its full-speed hub: hubs on hubs, but under NetBSD's xhci the
  #  devices behind it then stall now and then and rumpusb panics, xhci.c
  #  'xr != NULL'; ticket 0089)
  xhci) XPORTS=${XPORTS-8}; id=1b36:000d dev=qemu-xhci${XPORTS:+,p2=$XPORTS,p3=$XPORTS} ;;
  ehci) id=8086:24cd dev=usb-ehci ;;
  *) echo "rumpusbtest: no such HC $hc" >&2; exit 2 ;;
esac
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-rusb.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
truncate -s 16M "$work/stick.img"
printf 'RAINYDAY-RPUSB-BLOCK0' | dd of="$work/stick.img" conv=notrunc status=none   # (xusb reads block 0)
cat > "$work/run.sh" <<'EOF'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp /run
mount -t proc proc /proc
mount -t sysfs sys /sys
echo "rusb: gate $(ls /dev/vfio | tr '\n' ' ')"
(/bin/rumpusb > /tmp/ru.log 2>&1; echo "status $?" > /tmp/ru.exit) &   # (how it ended, if it does)
RU=$!
i=0; while [ $i -lt 100 ] && kill -0 $! 2>/dev/null; do usleep 100000; i=$((i+1)); done
sed 's/^/rusb: /' /tmp/ru.log | grep -v '^rusb: *$' | tail -n 60
if [ -x /bin/listdevs ]; then
  /bin/listdevs 2>&1 | sed 's/^/lusb: listdevs: /'
  /bin/xusb 46f4:0001 2>&1 | grep -v '^  000000[1-9a-f]' | sed 's/^/lusb: xusb: /' | tail -n 60
  /bin/usbreset 46f4:0001 2>&1 | sed 's/^/lusb: /'
  /bin/xusb 46f4:0001 2>&1 | grep -a 'RAINYDAY' | sed 's/^/lusb: after the resets: /'
  echo "lusb: rumpusb still up: $(kill -0 $! 2>/dev/null && echo yes || echo no)"
fi
if [ -x /bin/listdevs-linux ]; then
  echo "kusb: nodes: $(cd /dev/bus/usb 2>/dev/null && ls */* | tr '\n' ' ')"
  echo "kusb: sysfs: $(ls /sys/bus/usb/devices | tr '\n' ' ')"
  /bin/listdevs-linux 2>&1 | sed 's/^/kusb: listdevs: /'
  /bin/xusb-linux 46f4:0001 2>&1 | grep -v '^  000000[1-9a-f]' | sed 's/^/kusb: xusb: /' | tail -n 60
  /bin/usbreset-linux 46f4:0001 2>&1 | sed 's/^/kusb: /'
  /bin/xusb-linux 46f4:0001 2>&1 | grep -a 'RAINYDAY' | sed 's/^/kusb: after the resets: /'
  echo "kusb: nodes after: $(cd /dev/bus/usb 2>/dev/null && ls */* | tr '\n' ' ')"
  /bin/usbdiscardtest                   # (its own lines, unbuffered: QMP waits for its ready)
  echo "kusb: rumpusb still up: $(kill -0 $! 2>/dev/null && echo yes || echo no)"
fi
if [ -x /bin/usbhid ]; then             # the class drivers over usbfs (ticket 0089)
  /bin/usbhid -b -v > /tmp/uh.log 2>&1 &
  U=$!
  /bin/inputtest usb                    # (its own lines, unbuffered: QMP waits for its ready)
  grep -E "^(Uid|Seccomp|CapEff|CapBnd):" /proc/$U/status | sed "s/^/hidb: driver /"
  echo "hidb: driver root: $(ls /proc/$U/root/ 2>&1 | tr '\n' ' ')"
  i=0; while [ $i -lt 50 ] && ! [ -b /dev/nbd0 -a -s /sys/block/nbd0/size ] ; do usleep 100000; i=$((i+1)); done
  echo "hidb: disk: $(dd if=/dev/nbd0 bs=512 count=1 2>/dev/null | head -c 21)"
  # an FTDI bridge (QEMU's usb-serial; its other end the test's socket): a line each way
  i=0; while [ $i -lt 50 ] && ! [ -c /dev/ttyUSB0 ]; do usleep 100000; i=$((i+1)); done
  echo "hidb: serial node: $(stat -c '%A %u:%g %t,%T' /dev/ttyUSB0 2>&1)"
  stty -F /dev/ttyUSB0 115200 raw -echo 2>&1 | sed 's/^/hidb: stty: /'
  (timeout 8 head -c 15 /dev/ttyUSB0 > /tmp/ser.in) &
  SR=$!
  usleep 300000
  # (written by a child: this shell is init, a session leader without a
  #  terminal, and opening the tty itself would make it its controlling one;
  #  the port's going would then hang up the session, rumpusb with it)
  echo "hello-from-guest" | dd of=/dev/ttyUSB0 2>/dev/null
  wait $SR
  echo "hidb: serial in: $(cat /tmp/ser.in)"
  kill $U; i=0; while [ $i -lt 50 ] && kill -0 $U 2>/dev/null; do usleep 100000; i=$((i+1)); done
  grep -v 'field page\|ep [0-9]*:' /tmp/uh.log | sed 's/^/hidb: /'
  echo "hidb: rumpusb still up: $(kill -0 $RU 2>/dev/null && echo yes || { tail -n 5 /tmp/ru.log | sed 's/^/hidb: rumpusb: /'; echo "no ($(cat /tmp/ru.exit 2>/dev/null))"; })"
fi
if [ -x /bin/xusb-linux ] && kill -0 $RU 2>/dev/null; then   # hotplug (0082 item 9): QMP takes the stick out, then puts one in
  S=$(cd /sys/bus/usb/devices && for d in *; do [ "$(cat $d/idVendor 2>/dev/null)" = 46f4 ] && echo $d; done | head -1)
  N=/dev/bus/usb/$(printf %03d $(cat /sys/bus/usb/devices/$S/busnum))/$(printf %03d $(cat /sys/bus/usb/devices/$S/devnum))
  exec 7<$N
  echo "hplug: ready $N"
  i=0; while [ $i -lt 100 ] && [ -e $N ]; do usleep 100000; i=$((i+1)); done
  echo "hplug: node gone: $([ -e $N ] && echo no || echo yes); sysfs gone: $([ -e /sys/bus/usb/devices/$S ] && echo no || echo yes)"
  echo "hplug: a read of the held node: $(dd bs=18 count=1 <&7 2>&1 >/dev/null | grep -o 'No such device' | head -1)"
  exec 7<&-
  echo "hplug: removed"
  i=0; while [ $i -lt 100 ] && ! /bin/listdevs-linux 2>/dev/null | grep -q 46f4:0001; do usleep 100000; i=$((i+1)); done
  echo "hplug: back in: $(cd /dev/bus/usb 2>/dev/null && ls */* | tr '\n' ' ')"
  # (the new stick's device descriptor through its node, not a SCSI read:
  #  its first commands meet a unit attention, as SCSI says they should, and
  #  on that path QEMU 10.2's usb-storage asserts now and then,
  #  usb_packet_copy; block reads are checked above)
  S=$(cd /sys/bus/usb/devices && for d in *; do [ "$(cat $d/idVendor 2>/dev/null)" = 46f4 ] && echo $d; done | head -1)
  N=/dev/bus/usb/$(printf %03d $(cat /sys/bus/usb/devices/$S/busnum 2>/dev/null))/$(printf %03d $(cat /sys/bus/usb/devices/$S/devnum 2>/dev/null))
  echo "hplug: back: $(dd if=$N bs=18 count=1 2>/dev/null | od -An -tx1 | tr -s ' \n' ' ')"
  echo "hplug: rumpusb still up: $(kill -0 $RU 2>/dev/null && echo yes || echo no)"
fi
sed 's/^/rend: /' /tmp/ru.log      # (all it said: what led up to a panic)
echo RUSB-DONE
poweroff -f
EOF
chmod 755 "$work/run.sh"
extra=()
[[ -n $lu ]] && extra=("bin/listdevs=$lu/listdevs" "bin/xusb=$lu/xusb" "bin/usbreset=$lu/usbreset")
if [[ -n $ku ]]; then                   # (and DISCARDURB: one URB of three, user/usbdiscardtest.c)
  gcc -O2 -Wall -static -o "$work/usbdiscardtest" "$here/../user/usbdiscardtest.c" || exit 1
  extra+=("bin/listdevs-linux=$ku/listdevs" "bin/xusb-linux=$ku/xusb" "bin/usbreset-linux=$ku/usbreset"
          "bin/usbdiscardtest=$work/usbdiscardtest")
fi
if [[ -n ${USBHID:-} ]]; then           # USBHID=drivers/build/usbhid: usbhid -b, keys typed through QMP
  gcc -O2 -Wall -static -o "$work/inputtest" "$here/../user/inputtest.c" || exit 1
  extra+=("bin/usbhid=$USBHID" "bin/inputtest=$work/inputtest")
fi
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/rumpusb=$ru" "${extra[@]}" >/dev/null
ser=()                                  # (an FTDI bridge: full speed, so not on EHCI's high-speed-only ports)
[[ -n ${USBHID:-} && $hc == xhci ]] && ser=(-chardev "socket,id=ser,path=$work/ser,server=on,wait=off" -device usb-serial,bus=hc.0,chardev=ser)
machine=(-machine q35)
[[ -n ${IOMMU:-} ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
timeout 180 qemu-system-x86_64 -enable-kvm -cpu host -smp 2 "${machine[@]}" -m 512M -kernel "$kernel" \
  -initrd "$work/root.cpio" -serial "file:$work/console" -display none -no-reboot \
  -qmp "unix:$work/qmp,server,nowait" \
  -device "$dev,id=hc" -device usb-kbd,bus=hc.0 -device usb-tablet,bus=hc.0 \
  -drive "if=none,id=stick,format=raw,file=$work/stick.img" -device usb-storage,bus=hc.0,drive=stick,id=stickdev \
  ${ser[@]+"${ser[@]}"} \
  -append "vfio-pci.ids=$id ${CMDLINE:-}" </dev/null >/dev/null 2>"$work/qemu.err" &
if [[ -n ${USBHID:-} || -n $ku ]]; then # (as usbtest.sh: a key and the tablet once inputtest is ready)
  python3 -I - "$work" <<'PYEOF'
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
    if b'RUSB-DONE' in log(): return {}
    f.write(json.dumps({'execute': c, 'arguments': a} if a else {'execute': c}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
cmd('qmp_capabilities')
import threading, os
def serial():                           # usb-serial's other end: the guest's line, then ours
    if not os.path.exists(w + '/ser'): return
    c = socket.socket(socket.AF_UNIX); c.connect(w + '/ser'); got = b''
    c.settimeout(1)
    for _ in range(170):
        try: got += c.recv(256)
        except socket.timeout: pass
        if b'hello-from-guest' in got: break
    open(w + '/ser.got', 'wb').write(got)
    if b'hello-from-guest' in got: c.sendall(b'hello-from-host')
threading.Thread(target=serial, daemon=True).start()
def ev(*e): cmd('input-send-event', events=list(e))
for _ in range(1500):                   # (usbdiscardtest first, if it runs: the tablet moved)
    if b'usbdiscardtest: ready' in log() or b'inputtest: ready' in log() or b'RUSB-DONE' in log(): break
    time.sleep(0.1)
if b'usbdiscardtest: ready' in log():
    for x in (3000, 6000, 9000, 12000):
        time.sleep(0.3)
        ev({'type': 'abs', 'data': {'axis': 'x', 'value': x}}, {'type': 'abs', 'data': {'axis': 'y', 'value': x}})
    for _ in range(1500):
        if b'inputtest: ready' in log() or b'RUSB-DONE' in log(): break
        time.sleep(0.1)
time.sleep(0.3)
def hotplug():                          # (after the rest: the stick out, then in again)
    for _ in range(1500):
        if b'hplug: ready' in log() or b'RUSB-DONE' in log(): break
        time.sleep(0.1)
    if b'hplug: ready' not in log(): return
    cmd('device_del', id='stickdev')
    for _ in range(300):
        if b'hplug: removed' in log() or b'RUSB-DONE' in log(): break
        time.sleep(0.1)
    cmd('blockdev-add', **{'driver': 'raw', 'node-name': 'stick2', 'file': {'driver': 'file', 'filename': w + '/stick.img'}})
    # (XPORTS= : in again behind QEMU's hub, which usb-serial made at port 4)
    port = {'port': '4.2'} if os.path.exists(w + '/ser') and os.environ.get('XPORTS') == '' else {}
    cmd('device_add', driver='usb-storage', bus='hc.0', drive='stick2', id='stickdev2', **port)
ev({'type': 'key', 'data': {'down': True, 'key': {'type': 'qcode', 'data': 'a'}}}); time.sleep(0.2)
ev({'type': 'key', 'data': {'down': False, 'key': {'type': 'qcode', 'data': 'a'}}}); time.sleep(0.2)
ev({'type': 'abs', 'data': {'axis': 'x', 'value': 10000}}, {'type': 'abs', 'data': {'axis': 'y', 'value': 20000}}); time.sleep(0.2)
ev({'type': 'btn', 'data': {'down': True, 'button': 'left'}}); time.sleep(0.2)
ev({'type': 'btn', 'data': {'down': False, 'button': 'left'}}); time.sleep(0.2)
hotplug()
PYEOF
fi
wait
tr -d '\r' < "$work/console" > "$work/out"
c=$work/out
grep -a '^rusb:\|^lusb:\|^kusb:\|^hidb:\|^inputtest:\|^usbdiscardtest:\|^hplug:' "$c"
[[ -s $work/qemu.err ]] && sed 's/^/qemu: /' "$work/qemu.err" | tail -5
ok=1
need() { grep -aq "$1" "$c" || { echo "rumpusbtest: missing: $1"; ok=0; }; }
need '^rusb: rumpusb: up$'
need "^rusb: \[ *[0-9.]*\] usb0 at ${hc}0"
need '^rusb: \[ *[0-9.]*\] uhub0 at usb0'
[[ $(grep -ac '^rusb: \[ *[0-9.]*\] rdusb[0-9]* at uhub' "$c") -ge 3 ]] || { echo "rumpusbtest: fewer than 3 devices taken by rdusb"; ok=0; }
need '^rusb: \[ *[0-9.]*\] rdusb[0-9]*:    endpoint 81 in interrupt'      # (the keyboard's, or the tablet's)
need '^rusb: \[ *[0-9.]*\] rdusb[0-9]*:    endpoint [0-9a-f]* out bulk'     # (the stick's)
if [[ -n $lu ]]; then
  need '^lusb: listdevs: 46f4:0001'
  need '^lusb: listdevs: 0627:0001'
  need '^lusb: xusb: .*VID:PID 46F4:0001\|^lusb: xusb: *Mass Storage'
  need '^lusb: xusb:.*Max LBA'
  need '^lusb: xusb:.*Block Size'
  need '^lusb: xusb: *00000000  52 41 49 4e 59 44 41 59 2d 52 50 55 53 42 2d 42  RAINYDAY-RPUSB-B'
  grep -aq '^lusb: xusb:.*\(LIBUSB_ERROR\|failed\)' "$c" && { echo "rumpusbtest: xusb reports an error"; ok=0; }
  need '^lusb: usbreset: reset 2: done; product '
  need '^lusb: usbreset: ok$'
  need '^lusb: after the resets: .*RAINYDAY-RPUSB-B'
fi
if [[ -n $ku ]]; then
  need '^kusb: listdevs: 46f4:0001'
  need '^kusb: listdevs: 0627:0001'
  need '^kusb: xusb:.*Max LBA'
  need '^kusb: xusb: *00000000  52 41 49 4e 59 44 41 59 2d 52 50 55 53 42 2d 42  RAINYDAY-RPUSB-B'
  grep -aq '^kusb: xusb:.*\(LIBUSB_ERROR\|failed\)' "$c" && { echo "rumpusbtest: xusb (usbfs) reports an error"; ok=0; }
  need '^kusb: usbreset: reset 2: done; product '
  need '^kusb: usbreset: ok$'
  need '^kusb: after the resets: .*RAINYDAY-RPUSB-B'
  need '^usbdiscardtest: ok'
  need '^hplug: node gone: yes; sysfs gone: yes'
  need '^hplug: a read of the held node: No such device'
  need '^hplug: back:  *12 01 [0-9a-f ]*f4 46 01 00'      # (its descriptor: 46f4:0001)
  need '^hplug: rumpusb still up: yes'
  # (a reset keeps the device: the same nodes before and after)
  [[ $(grep -a '^kusb: nodes:' "$c" | cut -d: -f3-) == $(grep -a '^kusb: nodes after:' "$c" | cut -d: -f3-) ]] ||
    { echo "rumpusbtest: /dev/bus/usb changed across the resets"; ok=0; }
fi
if [[ -n ${USBHID:-} ]]; then
  need '^inputtest: ok'
  need '^hidb: disk: RAINYDAY-RPUSB-BLOCK0'
  if (( ${#ser[@]} )); then
    need '^hidb: usbhid: port [0-9]*: serial port (FTDI), ttyUSB0'
    need '^hidb: serial node: crw-rw---- 0:20 bc,0'      # (dialout is 20; 188 = 0xbc)
    need '^hidb: serial in: hello-from-host'
    grep -aq 'hello-from-guest' "$work/ser.got" 2>/dev/null || { echo "rumpusbtest: the guest's line did not come out of the FTDI"; ok=0; }
  fi
  need '^hidb: usbhid: port [0-9]*: .*(keyboard)'
  [[ $(grep -ac '^hidb: usbhid: port [0-9]*: .*gone' "$c") -ge $((${#ser[@]} ? 4 : 3)) ]] || { echo "rumpusbtest: usbhid did not let go of them all"; ok=0; }
  need '^hidb: rumpusb still up: yes'
  need '^hidb: driver Seccomp:[[:space:]]*2'
  need '^hidb: driver CapEff:[[:space:]]*0000000000000000'
  need '^hidb: driver CapBnd:[[:space:]]*0000000000000000'
fi
grep -aq '^RUSB-DONE' "$c" || { echo "rumpusbtest: did not finish"; ok=0; }
if [[ $ok == 1 ]]; then echo "rumpusbtest: PASS"; else echo "rumpusbtest: FAIL"; exit 1; fi
