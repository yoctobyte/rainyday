#!/usr/bin/env bash
# Suspend to RAM on the ports whose firmware does it (tickets 0067, 0167;
# x86-64 and i686: s3test.sh). The guest's own alarm (the clock chip's) wakes it.
#   aarch64  PSCI SYSTEM_SUSPEND. QEMU's firmware has none: tools/smccc-shim.S
#            (-DSLEEP) stands in, and overwrites what a real machine loses
#   armv7    the same, by tools/psci-shim32.S
#   riscv64, riscv32  SBI SUSP, OpenSBI's own test of it (the device tree
#            asks for that): five seconds, then until an interrupt
# After each sleep: the wall clock went on and the uptime did not; a mark in
# memory; two programs on each CPU share it (its timer ticks); floating point
# on the last CPU right all the while; a disk read back and written, the
# network answered.
# WAKE=button (aarch64, armv7): the machine's power button wakes it, no alarm: pressed
#   by the host. That press is not told to programs; one while awake is, before
# WAKE=serial: input on the serial port, which the tree given says is a wakeup-source
#   ARCH=aarch64 tools/suspendtest.sh IMAGE [BUSYBOX]    (MACHINE=, CPU=, SMP=n,
#   MEM=MiB, ROUNDS=n, DEVS=pci|mmio, QEMU_EXTRA="-device ...";
#   default 1 CPU, 2 rounds, pci)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=$(realpath "${1:?usage: suspendtest.sh IMAGE [BUSYBOX]}")
arch=${ARCH:-aarch64} smp=${SMP:-1} mem=${MEM:-512} rounds=${ROUNDS:-2}
bb=${2:-${RAINYDAY_ARCHES:-/scratch/rainyday}/$arch/busybox}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-suspend.XXXXXX") || exit 1
trap '[[ ${KEEP:-} == 1 ]] || rm -r -f "$work"' EXIT
cc() { ARCH=$arch "$here/arch-cc.sh" -O2 -w "$@"; }
cat > "$work/cpus.c" <<'EOC'
/* cpus spin N: floating point on CPU N, for ever, checked; cpus check N: do N CPUs run and tick;
   cpus off */
#define _GNU_SOURCE
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
static int pin(int n) { cpu_set_t s; CPU_ZERO(&s); CPU_SET(n, &s); return sched_setaffinity(0, sizeof s, &s) || sched_getcpu() != n; }
static double work(void) { volatile double x = 0; for (int k = 0; k < 20000; k++) x += k * 0.5 + (double)k / 3.0; return x; }
int main(int argc, char **argv)
{
    int n = argc > 2 ? atoi(argv[2]) : 0, bad = 0;
    if (argc < 3) { sync(); return reboot(RB_POWER_OFF); }
    if (!strcmp(argv[1], "spin")) {
        double want = work();
        if (pin(n)) return 1;
        while (work() == want) ;
        puts("sus: FAIL floating point wrong");
        return 1;
    }
    volatile unsigned long *c = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    for (int i = 0; i < n; i++) {
        pid_t p[2];
        c[0] = c[1] = 0;
        for (int k = 0; k < 2; k++)
            if (!(p[k] = fork())) { if (pin(i)) _exit(1); for (;;) c[k]++; }
        struct timespec t = { 1, 500000000 };
        nanosleep(&t, 0);
        if (!c[0] || !c[1]) { printf("sus: FAIL CPU %d: %lu and %lu\n", i, c[0], c[1]); bad = 1; }
        kill(p[0], 9), kill(p[1], 9);
        while (waitpid(p[0], 0, 0) > 0 || waitpid(p[1], 0, 0) > 0) ;
    }
    if (!bad) printf("sus: %d CPUs run\n", n);
    return bad;
}
EOC
cc -o "$work/cpus" "$work/cpus.c" || exit 1
evsize=24; [[ $arch == armv7 || $arch == riscv32 ]] && evsize=16           # (struct input_event)
cat > "$work/run.sh" <<EOS
#!/bin/ash
mount -t proc proc /proc 2>/dev/null
mkdir -p /sys /tmp; mount -t sysfs sysfs /sys
echo "sus: state [\$(cat /sys/power/state)] mem_sleep [\$(cat /sys/power/mem_sleep)]"
/bin/cpus spin $((smp - 1)) & spin=\$!
echo mark > /tmp/mark
ifconfig eth0 10.0.2.15 netmask 255.255.255.0 up
net() { ping -c 1 -W 10 10.0.2.2 > /dev/null 2>&1 && echo "sus: \$1: the network answers" || echo "sus: FAIL \$1: no network"; }
net before
if [ "${WAKE:-}" = button ]; then
  cat /dev/input/event0 > /tmp/ev & sleep 1
  echo "sus: press the button"; i=0
  while [ \$(wc -c < /tmp/ev) -lt $((4 * evsize)) ] && [ \$i -lt 20 ]; do sleep 1; i=\$((i + 1)); done
  sleep 1; [ \$(wc -c < /tmp/ev) = $((4 * evsize)) ] && echo "sus: pressed and let go" || echo "sus: FAIL the button: \$(wc -c < /tmp/ev) bytes of events"
fi
r=0
while [ \$r -lt $rounds ]; do
  echo "word \$r" > /tmp/w; dd if=/tmp/w of=/dev/vda bs=512 conv=sync 2>/dev/null; sync
  [ -n "${WAKE:-}" ] || echo +12 > /sys/class/rtc/rtc0/wakealarm || echo "sus: FAIL no alarm"
  echo "sus: to sleep"
  d=\$(date +%s); u=\$(cut -d. -f1 /proc/uptime)
  echo mem > /sys/power/state || echo "sus: FAIL the write to /sys/power/state"
  d=\$((\$(date +%s) - d)); u=\$((\$(cut -d. -f1 /proc/uptime) - u))
  echo "sus: round \$r: \$d s by the wall clock, \$u s up"
  s=\$(dmesg | sed -n 's/.*resumed, \([0-9]*\) s asleep.*/\1/p' | tail -n 1)
  s=\$((d - u - \${s:-99})); [ \$((d - u)) -ge 3 ] && [ \$s -ge -2 ] && [ \$s -le 2 ] || echo "sus: FAIL the clocks"
  [ -z "\$(cat /sys/class/rtc/rtc0/wakealarm)" ] || echo "sus: FAIL the alarm is still set"
  echo 3 > /proc/sys/vm/drop_caches
  [ "\$(cat /tmp/mark) \$(dd if=/dev/vda bs=6 count=1 2>/dev/null)" = "mark word \$r" ] || echo "sus: FAIL the mark or the disk"
  kill -0 \$spin || echo "sus: FAIL the program on the last CPU is gone"
  [ "${WAKE:-}" != button ] || [ \$(wc -c < /tmp/ev) = $((4 * evsize)) ] || echo "sus: FAIL the press that woke it was told"
  net "round \$r"
  /bin/cpus check $smp
  r=\$((r + 1))
done
echo SUS-DONE
kill \$spin
/bin/cpus
EOS
BUSYBOX_RUN=qemu-${arch/armv[67]/arm} "$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/cpus=$work/cpus" > /dev/null || { echo "suspendtest: no initramfs"; exit 1; }
truncate -s 1M "$work/disk"
bus=${DEVS:-pci}; [[ $bus == mmio ]] && bus=device
devs=(-drive "file=$work/disk,format=raw,if=none,id=d" -device "virtio-blk-$bus,drive=d" -netdev user,id=n -device "virtio-net-$bus,netdev=n" -global virtio-mmio.force-legacy=false)
common=(-smp "$smp" -m "$mem" -display none -no-reboot)
soft=0
case $arch in
  aarch64)
    n=$work/shim
    clang --target=aarch64-unknown-none-elf -DSLEEP -c -o "$n.o" "$here/smccc-shim.S" && ld.lld --image-base=0 -Ttext=0 -o "$n.elf" "$n.o" &&
      { llvm-objcopy -O binary "$n.elf" "$n" 2>/dev/null || llvm-objcopy-21 -O binary "$n.elf" "$n"; } && truncate -s 2M "$n" && cat "$kernel" >> "$n" || exit 1
    kernel=$n
    m=(-machine "${MACHINE:-virt,gic-version=3},virtualization=on" -cpu "${CPU:-cortex-a57}") ;;
  armv7)
    n=$work/shim
    clang --target=armv7a-unknown-none-eabi -c -o "$n.o" "$here/psci-shim32.S" && ld.lld --image-base=0 -Ttext=0 -o "$n.elf" "$n.o" &&
      { llvm-objcopy -O binary "$n.elf" "$n" 2>/dev/null || llvm-objcopy-21 -O binary "$n.elf" "$n"; } && truncate -s 64K "$n" && cat "$kernel" >> "$n" || exit 1
    kernel=$n
    m=(-machine "${MACHINE:-virt},virtualization=on" -cpu "${CPU:-cortex-a15}") ;;
  riscv*)
    soft=33                             # (its machine_halt ends by QEMU's test device)
    m=(-machine "${MACHINE:-virt}" -cpu "${CPU:-rv${arch#riscv}}")
    qemu-system-$arch -machine "${MACHINE:-virt},dumpdtb=$work/tree" "${m[@]:2}" "${common[@]}" > /dev/null 2>&1
    python3 -I - "$work/tree" <<'EOP' || exit 1
# a node chosen/opensbi-config at the end of /chosen
import struct, sys
b = open(sys.argv[1], 'rb').read()
h = list(struct.unpack('>10I', b[:40])); s, st = b[h[2]:h[2] + h[9]], b[h[3]:h[3] + h[8]]
at = depth = 0; chosen = end = None
while end is None:
    t, = struct.unpack_from('>I', s, at); at += 4
    if t == 1:
        z = s.index(b'\0', at); depth += 1
        if depth == 2 and s[at:z] == b'chosen': chosen = depth
        at = (z + 4) & ~3
    elif t == 2:
        if chosen == depth: end = at - 4
        depth -= 1
    elif t == 3:
        n, = struct.unpack_from('>I', s, at); at = (at + 8 + n + 3) & ~3
    elif t == 9: sys.exit('no /chosen')
w = lambda *v: struct.pack('>%dI' % len(v), *v)
c, p = len(st), len(st) + 11
node = w(1) + b'opensbi-config\0\0' + w(3, 15, c) + b'opensbi,config\0\0' + w(3, 0, p) + w(2)
st += b'compatible\0system-suspend-test\0'
s = s[:end] + node + s[end:]
rsv = b[h[4]:h[2]] if h[4] < h[2] else bytes(16)
o = 40 + len(rsv); h[1] = o + len(s) + len(st); h[2], h[3], h[4], h[8], h[9] = o, o + len(s), 40, len(st), len(s)
open(sys.argv[1], 'wb').write(w(*h) + rsv + s + st)
EOP
    m+=(-dtb "$work/tree") ;;
  *) echo "suspendtest: ARCH=aarch64, armv7, riscv64 or riscv32"; exit 2 ;;
esac
if [[ ${WAKE:-} == serial ]]; then      # the tree, its serial port a wakeup-source
  [[ $arch == riscv* ]] || { qemu-system-${arch/armv7/arm} -machine "${m[1]},dumpdtb=$work/tree" "${m[@]:2}" "${common[@]}" > /dev/null 2>&1; m+=(-dtb "$work/tree"); }
  python3 -I - "$work/tree" <<'EOP' || exit 1
import struct, sys
b = open(sys.argv[1], 'rb').read()
h = list(struct.unpack('>10I', b[:40])); s, st = b[h[2]:h[2] + h[9]], b[h[3]:h[3] + h[8]]
at = min(i for i in (s.find(b'\0\0\0\1pl011@'), s.find(b'\0\0\0\1serial@')) if i >= 0)
at = (s.index(b'\0', at + 4) + 4) & ~3
w = lambda *v: struct.pack('>%dI' % len(v), *v)
s = s[:at] + w(3, 0, len(st)) + s[at:]
st += b'wakeup-source\0'
rsv = b[h[4]:h[2]] if h[4] < h[2] else bytes(16)
o = 40 + len(rsv); h[1] = o + len(s) + len(st); h[2], h[3], h[4], h[8], h[9] = o, o + len(s), 40, len(st), len(s)
open(sys.argv[1], 'wb').write(w(*h) + rsv + s + st)
EOP
fi
common+=(${QEMU_EXTRA:-})                # (not in the tree above: QEMU adds what it has to say of them itself)
# the host's part: seconds after each sleep began, the button or a key
mkfifo "$work/in"; exec 3<> "$work/in"
said() { grep -ac "$1" "$work/console" 2> /dev/null; }
press() { python3 -Ic 'import socket, sys, time; s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.sendall(b"system_powerdown\n"); time.sleep(1)' "$work/mon"; }
if [[ ${WAKE:-} ]]; then
  ( [[ $WAKE == button ]] && { until [[ $(said "sus: press the button") -gt 0 ]]; do sleep 0.5; done; press; }
    for ((i = 1; i <= rounds; i++)); do
      until [[ $(said "sus: to sleep") -ge $i ]]; do sleep 0.5; done
      sleep 12
      [[ $(said "rainyday: resumed") -lt $i ]] || echo "sus: FAIL woken before anything was pressed" >> "$work/host"
      if [[ $WAKE == button ]]; then press; else printf 'x' >&3; fi
    done ) & host=$!
fi
timeout -k 5 "${TIMEOUT:-300}" "qemu-system-${arch/armv7/arm}" "${m[@]}" "${common[@]}" "${devs[@]}" -kernel "$kernel" -initrd "$work/root.cpio" \
  ${APPEND:+-append "$APPEND"} -serial stdio -monitor "unix:$work/mon,server=on,wait=off" <&3 > "$work/console" 2> "$work/err"; rc=$?
[[ ${host:-} ]] && kill "$host" 2> /dev/null
[[ -s $work/host ]] && cat "$work/host" >> "$work/console"
if [[ ${VERBOSE:-} ]]; then cat "$work/console"; else grep -a '^sus:\|suspend\|resumed\|asleep\|did not\|alarm\|panic\|^[Ss!]\r*$' "$work/console"; fi
if (( rc == soft )) && grep -aq SUS-DONE "$work/console" && [[ $(grep -ac 'CPUs run' "$work/console") == "$rounds" ]] &&
   [[ $(grep -ac 'rainyday: resumed' "$work/console") == "$rounds" ]] && ! grep -aq 'FAIL\|panic\|did not come back' "$work/console"; then
  echo "suspendtest: ok"; exit 0
fi
head -3 "$work/err"; echo "suspendtest: FAIL (QEMU $rc)"; exit 1
