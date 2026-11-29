#!/usr/bin/env bash
# Rainyday ACPI check: the namespace loads (no AML errors), PCI interrupts are
# routed, and QEMU's power button (system_powerdown over QMP) reaches user
# space as KEY_POWER on the "Power Button" device (user/inputtest power);
# /sys/firmware/acpi/tables has each table (its name its signature, its
# checksum good); then poweroff -f turns the machine off through \_S5 (QEMU exits by itself:
# no isa-debug-exit here, so nothing else would end it before the timeout).
#   tools/acpitest.sh KERNEL.elf BUSYBOX      (MACHINE=pc|q35|microvm,acpi=on,rtc=on, default q35;
#                                              POWER=1: tests/acpi/power.aml as an SSDT too
#                                              (a battery, AC adapter and shut lid),
#                                              VMM=ch: cloud-hypervisor instead,
#                                              its power button through the GED)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: acpitest.sh KERNEL BUSYBOX}
bb=${2:?busybox}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-acpi.XXXXXX")
trap '[[ ${KEEP:-} == 1 ]] || rm -r -f "$work"' EXIT
gcc -O2 -Wall -static -o "$work/inputtest" "$here/../user/inputtest.c" || exit 1
printf '#include <sys/reboot.h>\n#include <unistd.h>\nint main(void) { sync(); return reboot(RB_POWER_OFF); }\n' > "$work/off.c"
gcc -O2 -static -o "$work/poweroff" "$work/off.c" || exit 1
cat > "$work/run.sh" <<'EOS'
#!/bin/ash
mount -t proc proc /proc 2>/dev/null
mkdir -p /sys; mount -t sysfs sysfs /sys
bad=0; n=0
for t in /sys/firmware/acpi/tables/*; do
  name=${t##*/}; sig=$(dd if=$t bs=4 count=1 2>/dev/null)
  sum=$(od -An -v -tu1 $t | tr -s ' ' '\n' | awk '{ s += $1 } END { print s % 256 }')   # (no i++: pxx's BusyBox awk miscounts it)
  echo "tables: $name [$sig] $(wc -c < $t) bytes, sum $sum"
  case $name in "$sig"*) ;; *) bad=1 ;; esac
  [ "$sig" = FACS ] || [ "$sum" = 0 ] || bad=1
  n=$((n + 1))
done
[ $n -ge 3 ] && [ $bad = 0 ] && echo "acpitest: tables ok"   # (3: hardware-reduced, microvm: no FACS)
if [ -e /sys/class/power_supply/BAT0 ]; then   # (POWER=1: tests/acpi/power.aml)
  b=/sys/class/power_supply/BAT0
  echo "power: BAT0 $(cat $b/type) $(cat $b/status) $(cat $b/capacity)% $(cat $b/energy_now) $(cat $b/technology) $(cat $b/model_name); AC online $(cat /sys/class/power_supply/AC/online)"
  [ "$(cat $b/capacity)" = 75 ] && [ "$(cat $b/status)" = Discharging ] && [ "$(cat $b/energy_now)" = 36000000 ] &&
    [ "$(cat $b/technology)" = Li-ion ] && [ "$(cat /sys/class/power_supply/AC/online)" = 0 ] &&
    grep -q '^POWER_SUPPLY_CAPACITY=75$' $b/uevent && echo "acpitest: power supplies ok"
  /bin/inputtest power lid
else
  /bin/inputtest power
fi
echo ACPI-DONE
/bin/off
EOS
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/inputtest=$work/inputtest" "bin/off=$work/poweroff" >/dev/null
if [[ ${VMM:-qemu} == ch ]]; then
  # cloud-hypervisor: hardware-reduced ACPI, the button through its GED
  timeout 90 "${CLOUD_HYPERVISOR:-$HOME/vmm/cloud-hypervisor/cloud-hypervisor}" --kernel "$kernel" \
    --initramfs "$work/root.cpio" --cmdline "${CMDLINE:-}" --cpus boot=2 --memory size=512M \
    --serial file="$work/console" --console off --api-socket path="$work/api" </dev/null >/dev/null 2>&1 &
  vm=$!
  python3 -I - "$work" <<'EOP'
import socket, sys, time
w = sys.argv[1]
def log():
    try: return open(w + '/console', 'rb').read()
    except FileNotFoundError: return b''
for _ in range(600):
    if b'inputtest: ready' in log() or b'ACPI-DONE' in log(): break
    time.sleep(0.1)
time.sleep(0.3)
if b'inputtest: ready' in log():
    s = socket.socket(socket.AF_UNIX); s.connect(w + '/api')
    s.sendall(b'PUT /api/v1/vm.power-button HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n')
    s.recv(1000)
for _ in range(300):
    if b'ACPI-DONE' in log(): break
    time.sleep(0.1)
EOP
  wait "$vm"; rc=$?
  cat "$work/console"
  ok=1
  grep -q 'acpi: the power button' "$work/console" || { echo "acpitest: no power button event"; ok=0; }
  grep -q 'inputtest: ok' "$work/console" || ok=0
  (( rc == 0 )) || { echo "acpitest: no soft off (status $rc)"; ok=0; }
  (( ok )) && echo "acpitest: ok" || { echo "acpitest: FAIL"; exit 1; }
  exit 0
fi
timeout 90 qemu-system-x86_64 -enable-kvm -machine "${MACHINE:-q35}" -kernel "$kernel" -m 512M \
  -serial "file:$work/console" -display none -no-reboot \
  -qmp "unix:$work/qmp,server,nowait" -initrd "$work/root.cpio" -append "${CMDLINE:-}" \
  ${POWER:+-acpitable file="$here/../tests/acpi/power.aml"} </dev/null >/dev/null 2>&1 &
vm=$!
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
f = s.makefile('rw'); f.readline()
def cmd(c):
    f.write(json.dumps({'execute': c}) + '\n'); f.flush()
    while True:
        r = json.loads(f.readline())
        if 'return' in r or 'error' in r: return r
cmd('qmp_capabilities')
for _ in range(600):
    if b'inputtest: ready' in log() or b'ACPI-DONE' in log(): break
    time.sleep(0.1)
time.sleep(0.3)
if b'inputtest: ready' in log(): cmd('system_powerdown')
for _ in range(300):
    if b'ACPI-DONE' in log(): break
    time.sleep(0.1)
EOP
wait "$vm"; rc=$?
cat "$work/console"
ok=1
grep -q '^acpi: .*PCI interrupt routes' "$work/console" || { echo "acpitest: the namespace did not load cleanly"; ok=0; }
grep -q 'acpitest: tables ok' "$work/console" || { echo "acpitest: /sys/firmware/acpi/tables not as the firmware's"; ok=0; }
grep -q '^aml: ' "$work/console" && { echo "acpitest: AML errors"; ok=0; }
grep -q 'acpi: the power button' "$work/console" || { echo "acpitest: no power button event"; ok=0; }
grep -q 'inputtest: ok' "$work/console" || ok=0
grep -q 'ACPI-DONE' "$work/console" || ok=0
[[ -z ${POWER:-} ]] || grep -q 'acpitest: power supplies ok' "$work/console" || { echo "acpitest: the battery and adapter not as power.asl has them"; ok=0; }
(( rc == 0 )) || { echo "acpitest: no soft off (QEMU status $rc)"; ok=0; }
(( ok )) && echo "acpitest: ok" || { echo "acpitest: FAIL"; exit 1; }
