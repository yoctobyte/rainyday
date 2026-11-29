#!/usr/bin/env bash
# Rainyday PCI hotplug check (ticket 0067): QEMU pc's ACPI hotplug (the
# PIIX4 slots). device_add puts an e1000 in slot 6: the GPE, the slot's
# Notify (device check), the kernel finds the function, gives its BARs
# addresses and tells user space (the add uevent, its sysfs directory);
# device_del asks for it back: Notify (eject request), the remove uevent,
# _EJ0, and QEMU's DEVICE_DELETED says the slot is empty. Twice: the first
# time the guest hands it to the device gate (vfio-pci) before.
#   tools/hotplugtest.sh KERNEL.elf BUSYBOX      (MACHINE=q35: behind a PCIe root port;
#   NATIVE=1 with it: the port's own hotplug, pciehp, ACPI's off;
#   NIC=virtio-net-pci: that card instead of e1000/e1000e, virtio-pci's)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: hotplugtest.sh KERNEL BUSYBOX}
bb=${2:?busybox}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-hotplug.XXXXXX")
trap 'rm -r -f "$work"' EXIT
gcc -O2 -Wall -static -o "$work/hotplugtest" "$here/../user/hotplugtest.c" || exit 1
printf '#include <sys/reboot.h>\n#include <unistd.h>\nint main(void) { sync(); return reboot(RB_POWER_OFF); }\n' > "$work/off.c"
gcc -O2 -static -o "$work/poweroff" "$work/off.c" || exit 1
hpdrv=e1000; [[ ${NIC:-} == virtio* ]] && hpdrv=virtio-pci   # (the kernel driver expected to take it)
cat > "$work/run.sh" <<'EOS'
#!/bin/ash
mount -t proc proc /proc 2>/dev/null
mkdir -p /sys; mount -t sysfs sysfs /sys
/bin/hotplugtest $HPDRV
echo HOTPLUG-DONE
sleep 2   # (QEMU says DEVICE_DELETED once the card is gone: not cut short by the power off)
/bin/off
EOS
sed -i "s/\$HPDRV/$hpdrv/" "$work/run.sh"
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/hotplugtest=$work/hotplugtest" "bin/off=$work/poweroff" >/dev/null
# MACHINE=q35: the slot behind a PCIe root port (QEMU's ACPI hotplug there too)
if [[ ${MACHINE:-pc} == q35 ]]; then
  slot=(-device pcie-root-port,id=rp1,bus=pcie.0,addr=0x6,chassis=1,slot=1)
  [[ ${NATIVE:-0} == 1 ]] && slot+=(-global ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off)
  hp="'bus': 'rp1', 'addr': '0x0'"; nicdev=${NIC:-e1000e}
else
  slot=(); hp="'bus': 'pci.0', 'addr': '0x6'"; nicdev=${NIC:-e1000}
fi
export HP_ARGS="{'driver': '$nicdev', 'id': 'hp', $hp}"
timeout 90 qemu-system-x86_64 -enable-kvm -machine "${MACHINE:-pc}" "${slot[@]}" -kernel "$kernel" -m 512M \
  -serial "file:$work/console" -display none -no-reboot -nic none \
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
        if what in log() or b'HOTPLUG-DONE' in log(): return what in log()
        time.sleep(0.1)
    return False
cmd('qmp_capabilities')
deleted = 0
if wait(b'hotplugtest: ready', 600):
    for rnd in range(2):
        time.sleep(0.3)
        cmd('device_add', **eval(os.environ['HP_ARGS']))
        for _ in range(300):
            if log().count(b'hotplugtest: remove it') > rnd or b'HOTPLUG-DONE' in log(): break
            time.sleep(0.1)
        if log().count(b'hotplugtest: remove it') <= rnd: break
        cmd('device_del', id='hp')
        s.settimeout(15)
        try:
            while events.count('DEVICE_DELETED') <= rnd:
                r = json.loads(f.readline())
                if 'event' in r: events.append(r['event'])
        except Exception: break
        s.settimeout(None)
        deleted += 1
print("events", events, flush=True)
print(deleted == 2 and 'qmp: deleted' or 'qmp: not deleted', flush=True)
wait(b'HOTPLUG-DONE')
EOP
wait "$vm"; rc=$?
cat "$work/console" "$work/qmp.log"
ok=1
grep -q 'hotplugtest: ok' "$work/console" || ok=0
grep -q '^qmp: deleted' "$work/qmp.log" || { echo "hotplugtest: QEMU's slot was not emptied (no _EJ0)"; ok=0; }
grep -q '^aml: ' "$work/console" && { echo "hotplugtest: AML errors"; ok=0; }
(( rc == 0 )) || { echo "hotplugtest: no soft off (QEMU status $rc)"; ok=0; }
(( ok )) && echo "hotplugtest: ok" || { echo "hotplugtest: FAIL"; exit 1; }
