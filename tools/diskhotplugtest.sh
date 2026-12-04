#!/usr/bin/env bash
# A disk hot-added and ejected while mounted (ticket 0067): QEMU's
# device_add puts a virtio-blk disk (an MBR, one partition with ext2
# holding hello.txt) in a hotplug slot; the kernel's virtio-blk takes it,
# reads its partition table and makes /dev/NODE and /dev/PART; the guest
# mounts vda1 and reads the file. device_del then asks for it back while
# it is mounted: the driver lets go (its request finished, the device
# reset), the nodes go, a read of a file not yet read fails with EIO, and
# the filesystem still unmounts. Then the same disk again: back as
# /dev/NODE, mounted and read.
#   tools/diskhotplugtest.sh KERNEL.elf BUSYBOX      (MACHINE=pc|q35, default pc;
#   DISK=nvme: an NVMe controller instead, its namespace nvme0n1;
#   DISK=ahci: an AHCI controller with the disk (sda) in the slot from the
#   start, as QEMU puts no disk on one hot-added: one round, the eject;
#   BRIDGE=1: a PCI bridge hot-added first (pci-bridge on pc, pcie-pci-bridge
#   in q35's root port) and the disk behind it at once; the bridge ejected;
#   with NESTED=1 a second bridge behind the first, the disk behind that:
#   the first's bus range must leave the second a number)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: diskhotplugtest.sh KERNEL BUSYBOX}
bb=${2:?busybox}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-diskhp.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -r -f "$work"' EXIT
mkdir "$work/fs"
echo "hello from the hot disk" > "$work/fs/hello.txt"
head -c 200000 /dev/urandom > "$work/fs/later.bin"
truncate -s 33M "$work/fs.img"
mke2fs -q -t ext2 -b 1024 -d "$work/fs" "$work/fs.img" 32M
truncate -s 34M "$work/disk.img"
printf 'label: dos\nstart=2048, size=65536, type=83\n' | sfdisk -q "$work/disk.img" >/dev/null
dd if="$work/fs.img" of="$work/disk.img" bs=512 seek=2048 count=65536 conv=notrunc status=none
printf '#include <sys/reboot.h>\n#include <unistd.h>\nint main(void) { sync(); return reboot(RB_POWER_OFF); }\n' > "$work/off.c"
gcc -O2 -static -o "$work/poweroff" "$work/off.c" || exit 1
case ${DISK:-virtio} in
  nvme) node=nvme0n1; part=nvme0n1p1; hpdev="'driver': 'nvme', 'serial': 'hot1'" ;;
  ahci) node=sda; part=sda1; hpdev= ;;
  *) node=vda; part=vda1; hpdev="'driver': 'virtio-blk-pci'" ;;
esac
cat > "$work/run.sh" <<'EOS'
#!/bin/ash
mount -t proc proc /proc 2>/dev/null
mkdir -p /sys /mnt; mount -t sysfs sysfs /sys
waitfor() { i=0; while [ $i -lt 20 ]; do [ $1 "$2" ] && return 0; sleep 1; i=$((i+1)); done; return 1; }
echo "disk: ready"
for r in ROUNDS; do
  waitfor -b /dev/PART || { echo "disk: FAIL no /dev/PART (round $r)"; break; }
  mount -t ext2 /dev/PART /mnt && echo "disk: read $(cat /mnt/hello.txt)"
  if [ $r = 0 ]; then
    echo "disk: eject it"
    i=0; while [ -b /dev/NODE ] && [ $i -lt 20 ]; do sleep 1; i=$((i+1)); done
    [ -b /dev/NODE ] || [ -b /dev/PART ] || echo "disk: the nodes went"
    if cat /mnt/later.bin > /dev/null 2> /tmp/err; then echo "disk: FAIL read after the eject"; else echo "disk: read after the eject: $(cat /tmp/err)"; fi
    umount /mnt && echo "disk: unmounted"
    echo "disk: again"
  else
    umount /mnt
    echo "disk: done"
  fi
done
[ ROUNDS = 0 ] && echo "disk: done"
echo DISK-DONE
/bin/off
EOS
rounds="0 1"; [[ ${DISK:-} == ahci ]] && rounds=0
sed -i "s/PART/$part/g; s/NODE/$node/g; s/ROUNDS/$rounds/g" "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/off=$work/poweroff" >/dev/null
if [[ ${MACHINE:-pc} == q35 ]]; then
  slot=(-device pcie-root-port,id=rp1,bus=pcie.0,addr=0x6,chassis=1,slot=1); bus="'bus': 'rp1', 'addr': '0x0'"
  cold=(-device ahci,id=hp,bus=rp1,addr=0x0)
else
  slot=(); bus="'bus': 'pci.0', 'addr': '0x6'"
  cold=(-device ahci,id=hp,bus=pci.0,addr=0x6)
fi
if [[ ${DISK:-} == ahci ]]; then
  slot+=("${cold[@]}" -device ide-hd,drive=hd,bus=hp.0); export COLD=1
else
  export COLD=0
fi
if [[ ${BRIDGE:-} == 1 ]]; then
  if [[ ${MACHINE:-pc} == q35 ]]; then
    slot=(-device pcie-root-port,id=rp1,bus=pcie.0,addr=0x6,chassis=1,slot=1,bus-reserve=2)
    br="{'driver': 'pcie-pci-bridge', 'id': 'br', 'bus': 'rp1', 'addr': '0x0'}"
  else
    br="{'driver': 'pci-bridge', 'id': 'br', 'chassis_nr': 1, 'bus': 'pci.0', 'addr': '0x6'}"
  fi
  if [[ ${NESTED:-} == 1 ]]; then        # (a bridge behind the bridge, the disk behind that)
    br2="{'driver': 'pci-bridge', 'id': 'br2', 'chassis_nr': 2, 'bus': 'br', 'addr': '0x2'}"
    export HP_LIST="[$br, $br2, {$hpdev, 'drive': 'hd', 'id': 'hp', 'bus': 'br2', 'addr': '0x1'}]" HP_DEL=br
  else
    export HP_LIST="[$br, {$hpdev, 'drive': 'hd', 'id': 'hp', 'bus': 'br', 'addr': '0x1'}]" HP_DEL=br
  fi
else
  export HP_LIST="[{$hpdev, 'drive': 'hd', 'id': 'hp', $bus}]" HP_DEL=hp
fi
timeout 120 qemu-system-x86_64 -enable-kvm -machine "${MACHINE:-pc}" "${slot[@]}" -kernel "$kernel" -m 512M \
  -serial "file:$work/console" -display none -no-reboot -nic none \
  -blockdev "driver=file,filename=$work/disk.img,node-name=hd" \
  -qmp "unix:$work/qmp,server,nowait" -initrd "$work/root.cpio" -append "${CMDLINE:-}" </dev/null >/dev/null 2>&1 &
vm=$!
python3 -I - "$work" <<'EOP' > "$work/qmp.log"
import socket, sys, time, json, os
w = sys.argv[1]
def log():
    try: return open(w + '/console', 'rb').read()
    except FileNotFoundError: return b''
for _ in range(100):
    try:
        s = socket.socket(socket.AF_UNIX); s.connect(w + '/qmp'); break
    except OSError: time.sleep(0.1)
f = s.makefile('rw'); f.readline()
events = []
def cmd(c, **a):
    f.write(json.dumps({'execute': c, 'arguments': a}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'event' in r: events.append(r['event']); continue
        print(c, r, flush=True)
        if 'return' in r or 'error' in r: return r
def wait(what, n=300):
    for _ in range(n):
        if what in log() or b'DISK-DONE' in log(): return what in log()
        time.sleep(0.1)
    return False
cmd('qmp_capabilities')
cold = os.environ['COLD'] == '1'
if wait(b'disk: ready', 600):
    time.sleep(0.3)
    if not cold:
        cmd('stop')                     # (both at once, as a dock's: the bridge and what is behind it)
        for a in eval(os.environ['HP_LIST']): cmd('device_add', **a)
        cmd('cont')
    if wait(b'disk: eject it'):
        cmd('device_del', id=os.environ['HP_DEL'])
        s.settimeout(15)
        try:
            while 'DEVICE_DELETED' not in events:
                r = json.loads(f.readline())
                if 'event' in r: events.append(r['event'])
            print('qmp: deleted', flush=True)
        except Exception: pass
        s.settimeout(None)
        if not cold and wait(b'disk: again'):
            time.sleep(0.5)
            cmd('stop')
            for a in eval(os.environ['HP_LIST']): cmd('device_add', **a)
            cmd('cont')
wait(b'DISK-DONE', 600)
EOP
wait "$vm"; rc=$?
cat "$work/console" "$work/qmp.log"
ok=1
want=2; [[ ${DISK:-} == ahci ]] && want=1
[[ $(grep -c '^disk: read hello from the hot disk' "$work/console") == "$want" ]] || { echo "diskhotplugtest: the file not read both times"; ok=0; }
grep -q '^disk: the nodes went' "$work/console" || ok=0
grep -q '^disk: read after the eject: .*Input/output error' "$work/console" || { echo "diskhotplugtest: no EIO after the eject"; ok=0; }
grep -q '^disk: unmounted' "$work/console" || ok=0
grep -q '^disk: done' "$work/console" || ok=0
grep -q '^qmp: deleted' "$work/qmp.log" || { echo "diskhotplugtest: QEMU's slot not emptied"; ok=0; }
grep -q 'FAIL' "$work/console" && ok=0
(( rc == 0 )) || { echo "diskhotplugtest: no soft off (QEMU status $rc)"; ok=0; }
(( ok )) && echo "diskhotplugtest: ok" || { echo "diskhotplugtest: FAIL"; exit 1; }
