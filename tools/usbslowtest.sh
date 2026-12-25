#!/bin/bash
# Rainyday: a USB disk that is slow to answer, through usbhid and nbd: what
# is written arrives whole, with no I/O error. QEMU holds the disk's writes
# back (its throttle), as a busy host, a disk spinning up or a worn stick does:
#   slow   every 128 KiB takes 8 s (the command's status comes that late)
#   stuck  one write takes longer than the 30 s a command has, and then the
#          disk is itself again: the command is given up, the disk reset, and
#          the write done once more
# usage: tools/usbslowtest.sh KERNEL.elf BUSYBOX [slow|stuck ...]   (both; about a minute, at the same time)
#   DRIVERS=build-pxx  usbhid as pxx built it; KEEP=1 keeps the work directory
#   HC=usb-ehci        another controller (default qemu-xhci), GATE= its PCI id
set -u
here=$(cd "$(dirname "$0")" && pwd)
[[ $# -ge 2 ]] || { sed -n '2,12s/^# \?//p' "$0"; exit 2; }
kernel=$1 bb=$2
shift 2
drv=$here/../drivers/${DRIVERS:-build}/usbhid
[[ -f $drv && -x $drv ]] || { echo "usbslowtest: no $drv (make -C drivers)"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-us.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -rf -- "$work"' EXIT
head -c 393216 /dev/urandom > "$work/data"
sum=$(md5sum < "$work/data" | cut -d' ' -f1)
cat > "$work/run.sh" <<'EOS'
#!/bin/sh
exec </dev/console >/dev/console 2>&1
mkdir -p /proc /sys /tmp
mount -t proc proc /proc
mount -t sysfs sys /sys
/bin/usbhid &
D=$!
i=0; while [ ! -e /dev/nbd0 ] || [ "$(blockdev --getsize64 /dev/nbd0 2>/dev/null)" = 0 ]; do
  [ $i -ge 100 ] && break; usleep 100000; i=$((i+1)); done
echo "us: writing"
dd if=/data of=/dev/nbd0 bs=128k conv=fsync 2>/tmp/dd && echo "us: written" || sed 's/^/us: dd: /' /tmp/dd
echo "us: uptime $(cut -d' ' -f1 /proc/uptime)"
kill $D; wait $D
echo US-DONE
poweroff -f
EOS
chmod 755 "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/usbhid=$drv" "data=$work/data" >/dev/null || exit 1

one()
{
    local w=$work/$1 rate=16384
    [[ $1 == stuck ]] && rate=3276      # (128 KiB in 40 s; QEMU stands still from the command's end at 30 s until
                                        # then, takes the let-go below, and serves the second try at once)
    mkdir "$w"
    truncate -s 16M "$w/disk"
    timeout -k 5 170 qemu-system-x86_64 -enable-kvm -cpu host -machine q35 -m 256M -kernel "$kernel" \
        -initrd "$work/root.cpio" -append "vfio-pci.ids=${GATE:-1b36:000d}" \
        -serial "file:$w/console" -display none -no-reboot -nic none -qmp "unix:$w/qmp,server,nowait" \
        -device "${HC:-qemu-xhci},id=hc" -drive "if=none,id=d,format=raw,file=$w/disk,throttling.bps-write=$rate" \
        -device usb-storage,bus=hc.0,drive=d </dev/null >"$w/qemu" 2>&1 &
    local q=$!
    if [[ $1 == stuck ]]; then
        python3 -I - "$w" <<'EOP'
import json, socket, sys, time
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
    f.write(json.dumps({'execute': c, 'arguments': a}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
cmd('qmp_capabilities')
for _ in range(300):
    if b'us: writing' in log() or b'US-DONE' in log(): break
    time.sleep(0.1)
for _ in range(330):                    # (past the 30 s; an answer before that ends it too)
    if b'US-DONE' in log(): break
    time.sleep(0.1)
if b'US-DONE' not in log():
    r = cmd('block_set_io_throttle', device='d', bps=0, bps_rd=0, bps_wr=0, iops=0, iops_rd=0, iops_wr=0)
    if 'error' in r: print('usbslowtest: qmp:', r)
EOP
    fi
    wait $q
    tr -d '\r' < "$w/console" | grep -E '^us: |^usbhid: |nbd0' | sed "s/^/$1: /"
    [[ -s $w/qemu ]] && sed "s/^/$1: qemu: /" "$w/qemu"
    if grep -q '^us: written' "$w/console" && ! grep -q 'failed (' "$w/console" &&
       [[ $(head -c 393216 "$w/disk" | md5sum | cut -d' ' -f1) == "$sum" ]]; then
        echo "usbslowtest: $1: ok"
    else
        echo "usbslowtest: $1: FAIL"
        return 1
    fi
}

[[ $# -gt 0 ]] || set -- slow stuck
pids=()
for t; do
    one "$t" > "$work/$t.out" 2>&1 &
    pids+=($!)
done
bad=0
for p in "${pids[@]}"; do wait "$p" || bad=1; done
for t; do cat "$work/$t.out"; done
exit $bad
