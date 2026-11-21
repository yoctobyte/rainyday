#!/usr/bin/env bash
# Rainyday: power off and restart as a real PC needs them (ticket 0063), in
# QEMU without isa-debug-exit, so only the machine's own ways end it:
#   off      q35, 4 CPUs (three kept busy), a SATA, an NVMe and a virtio
#            disk, each written; then reboot(RB_POWER_OFF). Each disk's
#            write cache flushed (QEMU's trace: FLUSH CACHE EXT on the
#            SATA disk, a Flush on the NVMe namespace; the kernel's word
#            for each), the NVMe controller told (shutdown notification),
#            and the machine off through \_S5 (QEMU status 0).
#   restart  reboot=acpi|kbd|pci|triple, each in a boot of its own (pc and
#            q35): reboot(RB_AUTOBOOT) ends QEMU (-no-reboot) by that way,
#            the last "restart: by" line names it (pc's FADT has no reset
#            register: there reboot=acpi is the keyboard controller's).
#   panic    panic=1: a double fault (selftest.probe) panics, and the
#            machine restarts a second later.
#   button   busybox acpid with the live image's handler for the power
#            button (tools/live/acpi-power-button, its poweroff made the
#            test's): QEMU's power button (QMP system_powerdown) turns the
#            machine off.
#   tools/downtest.sh KERNEL.elf BUSYBOX      prints "downtest: PASS" or FAIL
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: downtest.sh KERNEL BUSYBOX}
bb=${2:?busybox}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-down.XXXXXX")
trap 'rm -r -f "$work"' EXIT
cat > "$work/down.c" <<'EOC'
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/reboot.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "spin") == 0)
        for (;;)
            getppid();                  /* (a CPU busy in and out of the kernel) */
    if (argc > 1 && strcmp(argv[1], "write") == 0) {
        char buf[4096];
        memset(buf, 0x5A, sizeof buf);
        for (int i = 2; i < argc; i++) {
            int fd = open(argv[i], O_WRONLY);
            if (fd < 0 || write(fd, buf, sizeof buf) != sizeof buf) {
                printf("down: cannot write %s\n", argv[i]);
                return 1;
            }
            close(fd);
        }
        return 0;
    }
    sync();
    return reboot(argc > 1 && strcmp(argv[1], "restart") == 0 ? RB_AUTOBOOT : RB_POWER_OFF);
}
EOC
gcc -O2 -Wall -static -o "$work/down" "$work/down.c" || exit 1
gcc -O2 -Wall -Wno-unused-result -static -o "$work/dftest" "$here/../user/dftest.c" || exit 1
cat > "$work/run.sh" <<'EOS'
#!/bin/ash
mount -t proc proc /proc 2>/dev/null
mode=$(cat /proc/cmdline | sed -n 's/.*down=\([a-z]*\).*/\1/p')
case $mode in
off)
  /bin/down spin & /bin/down spin & /bin/down spin &
  /bin/down write /dev/sda /dev/nvme0n1 /dev/vda && echo DOWN-WRITTEN
  /bin/down off ;;
restart) /bin/down restart ;;
panic) /bin/dftest ;;
button)
  mkdir -p /etc/acpi/PWRF /var/log    # (Alpine has /var/log: acpid logs there)
  sed 's|^poweroff$|/bin/down off|' /etc/acpi-power-button > /etc/acpi/PWRF/00000080
  chmod 755 /etc/acpi/PWRF/00000080
  acpid -f &
  sleep 1; echo DOWN-BUTTON-READY; sleep 60 ;;
esac
echo DOWN-RETURNED
EOS
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/down=$work/down" "bin/dftest=$work/dftest" \
  "etc/acpi-power-button=$here/live/acpi-power-button" >/dev/null
ok=1
boot() {   # MACHINE APPEND EXTRA...: QEMU's status; the console in $work/console
  local m=$1 a=$2; shift 2
  rm -f "$work/console" "$work/trace"
  timeout 90 qemu-system-x86_64 -enable-kvm -machine "$m" -kernel "$kernel" -m 512M \
    -serial "file:$work/console" -display none -no-reboot \
    -initrd "$work/root.cpio" -append "$a" "$@" </dev/null >/dev/null 2>&1
}
for f in sata nvme vd; do truncate -s 8M "$work/$f.img"; done
boot q35 "down=off" -smp 4 \
  -drive "if=none,id=s,file=$work/sata.img,format=raw" -device ide-hd,drive=s,bus=ide.0 \
  -drive "if=none,id=n,file=$work/nvme.img,format=raw" -device nvme,serial=down,drive=n \
  -drive "if=virtio,file=$work/vd.img,format=raw" \
  -D "$work/trace" -trace ide_bus_exec_cmd -trace pci_nvme_flush_ns -trace pci_nvme_mmio_shutdown_set
rc=$?
grep -aq DOWN-WRITTEN "$work/console" || { cat "$work/console"; echo "downtest off: the disks were not written"; ok=0; }
grep -aq "rainyday: restart\|DOWN-RETURNED\|did not turn off" "$work/console" && { echo "downtest off: it did not turn off"; ok=0; }
(( rc == 0 )) || { tail -20 "$work/console"; echo "downtest off: QEMU status $rc (not off through \\_S5)"; ok=0; }
for d in sda nvme0n1 vda; do
  grep -aq "rainyday: $d: its write cache flushed" "$work/console" || { echo "downtest off: $d not flushed"; ok=0; }
done
grep -aqE "ide_bus_exec_cmd .*cmd 0xea" "$work/trace" || { echo "downtest off: no FLUSH CACHE EXT in QEMU's trace"; ok=0; }
grep -aq "pci_nvme_flush_ns" "$work/trace" || { echo "downtest off: no NVMe Flush in QEMU's trace"; ok=0; }
grep -aq "pci_nvme_mmio_shutdown_set" "$work/trace" || { echo "downtest off: no NVMe shutdown notification"; ok=0; }
grep -aq "did not stop" "$work/console" && { echo "downtest off: a CPU did not stop"; ok=0; }
grep -aq "shutdown not done" "$work/console" && { echo "downtest off: the NVMe shutdown did not complete"; ok=0; }
echo "downtest off: done (status $rc)"
for m in pc q35; do
  for way in acpi kbd pci triple; do
    boot $m "down=restart reboot=$way"
    rc=$?
    last=$(grep -a "rainyday: restart: by" "$work/console" | tail -1)
    # (QEMU's pc has no reset register in its FADT: reboot=acpi goes on to the next way)
    want=$(case $m-$way in pc-acpi) echo "keyboard controller";; *-acpi) echo "FADT's reset register";;
                        *-pci) echo "(CF9)";; *-triple) echo "triple fault";; *-kbd) echo "keyboard controller";; esac)
    if (( rc != 0 )) || [[ $last != *"$want"* ]]; then
      tail -5 "$work/console"; echo "downtest restart $m $way: status $rc, last: ${last:-none}"; ok=0
    else
      echo "downtest restart $m $way: ok"
    fi
  done
done
boot q35 "down=panic panic=1 selftest.probe=1" -smp 2
rc=$?
if (( rc != 0 )) || ! grep -aq "panic: double fault" "$work/console" || ! grep -aq "restarting in 1 seconds" "$work/console" ||
   ! grep -aq "rainyday: restart: by" "$work/console"; then
  tail -8 "$work/console"; echo "downtest panic: status $rc, no restart after the panic"; ok=0
else
  echo "downtest panic: ok"
fi
rm -f "$work/console"
timeout 90 qemu-system-x86_64 -enable-kvm -machine q35 -kernel "$kernel" -m 512M \
  -serial "file:$work/console" -display none -no-reboot -qmp "unix:$work/qmp,server,nowait" \
  -initrd "$work/root.cpio" -append "down=button" </dev/null >/dev/null 2>&1 &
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
    if b'DOWN-BUTTON-READY' in log(): break
    time.sleep(0.1)
cmd('system_powerdown')
EOP
wait "$vm"; rc=$?
if (( rc != 0 )) || ! grep -aq "acpi: the power button" "$work/console" || grep -aq DOWN-RETURNED "$work/console"; then
  tail -25 "$work/console"; echo "downtest button: status $rc, the power button did not turn it off"; ok=0
else
  echo "downtest button: ok"
fi
(( ok )) && echo "downtest: PASS" || { echo "downtest: FAIL"; exit 1; }
