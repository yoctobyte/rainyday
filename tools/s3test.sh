#!/usr/bin/env bash
# Rainyday suspend to RAM (ACPI S3, ticket 0067): the guest writes "mem" to
# /sys/power/state; QEMU says SUSPEND; after a few seconds QMP's
# system_wakeup wakes it (the firmware, then the kernel's waking vector);
# the write returns, and the guest checks it still works: the timer (a
# sleep), the realtime clock moved on by the time asleep, a pipeline, the
# serial line's input (a line typed in after the wake), then powers off.
# With SMP=n (default 1) the other CPUs are parked and come back: after each
# wake every CPU runs a check (it is there, the monotonic clock agrees), and
# a process doing floating point on CPU 1 all through the sleep must still
# be running, its results right.
# IOMMU=1: q35 with VT-d and interrupt remapping (both set up again after
# the wake: the timer, the serial line's interrupts go through it).
# NIC=model (e1000, e1000e, virtio-net-pci; virtio1: a 1.x-only one): a card its driver quiets and
# sets up again; after each wake a TCP connection through it (QEMU's user
# network reaches a web server on the host as 10.0.2.2) must bring a file back.
# DISK=virtio|virtio1|ahci|nvme: a disk its driver quiets (the request under way
# finished first) and sets up again; a reader goes on at it all through the
# sleep, and after each wake its first sector reads back as written and a
# new word written reads back.
# INPUT=1: the PS/2 keyboard and mouse: a key held down as it goes to sleep is
# not down after (its release was slept through); both work after each wake.
# WAKE=rtc: no system_wakeup; the guest's own clock alarm wakes it (round 0
# by sysfs's wakealarm, the others by BusyBox's rtcwake: its ioctls); an
# alarm 2 days ahead refused (QEMU's FADT names no day alarm register).
# GATE=1: an NVMe controller kept for the device gate, driven from user
# space by user/gatepm (rainyday/vfio_pm.h): first a driver that does not
# handle sleep (suspend refused at once), then one that never answers
# (called off after pm_freeze_timeout, the driver told, its device as it
# was), then one that does: each round it shuts its controller down, and
# after the wake sets it up again and reads its block 0.
#   tools/s3test.sh KERNEL.elf BUSYBOX      (MACHINE=pc|q35, ROUNDS=n, SMP=n: default pc, 2, 1)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: s3test.sh KERNEL BUSYBOX}
bb=${2:?busybox}
arch=${ARCH:-x86_64}                    # (ARCH=i686: KERNEL that one's rainyday.elf, BUSYBOX too)
cc() { if [[ $arch == x86_64 ]]; then gcc -O2 -static "$@"; else ARCH=$arch "$here/arch-cc.sh" -O2 -w "$@"; fi; }
[[ $arch == i686 ]] && export BUSYBOX_RUN=env
rounds=${ROUNDS:-2}
smp=${SMP:-1}
port=$((20000 + RANDOM % 20000))
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-s3.XXXXXX") || exit 1
trap 'rm -r -f "$work"' EXIT
devs=; drive=()
n=0; nvd=0; letters=abcd
for d in ${DISK:-}; do       # (several: "nvme ahci virtio")
  img="$work/disk$n.img"; id=d$n
  case $d in
    virtio) devs="$devs vd${letters:nvd++:1}"; drive+=(-drive "file=$img,format=raw,if=virtio") ;;
    virtio1) devs="$devs vd${letters:nvd++:1}"; drive+=(-drive "file=$img,format=raw,if=none,id=$id" -device virtio-blk-pci,drive=$id,disable-legacy=on) ;;
    ahci) devs="$devs sda"; drive+=(-drive "file=$img,format=raw,if=none,id=$id" -device ahci,id=ahci -device ide-hd,drive=$id,bus=ahci.0) ;;
    nvme) devs="$devs nvme0n1"; drive+=(-drive "file=$img,format=raw,if=none,id=$id" -device nvme,serial=s3test,drive=$id) ;;
    *) echo "s3test: DISK=virtio|virtio1|ahci|nvme (or several)"; exit 2 ;;
  esac
  truncate -s 16M "$img"
  printf 'word-0' | dd of="$img" conv=notrunc 2>/dev/null
  n=$((n + 1))
done
printf '#include <sys/reboot.h>\n#include <unistd.h>\nint main(void) { sync(); return reboot(RB_POWER_OFF); }\n' > "$work/off.c"
cc -o "$work/poweroff" "$work/off.c" || exit 1
cat > "$work/cpus.c" <<'EOC'
#define _GNU_SOURCE
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static void pin(int c) { cpu_set_t s; CPU_ZERO(&s); CPU_SET(c, &s); if (sched_setaffinity(0, sizeof s, &s)) { printf("s3: cpu %d: cannot pin\n", c); exit(1); } }
static double work(void) { volatile double x = 0; for (int k = 0; k < 200000; k++) x += k * 0.5 + (double)k / 3.0; return x; }
int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "spin")) {    /* floating point on one CPU, for ever */
        pin(atoi(argv[2]));
        double want = work();
        for (;;)
            if (work() != want) { printf("s3: spin: wrong result (FPU state lost)\n"); fflush(stdout); return 1; }
    }
    int n = atoi(argv[2]), bad = 0;
    struct timespec prev = { 0, 0 };
    for (int c = 0; c < n; c++) {
        pin(c);
        struct timespec t;
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (sched_getcpu() != c) { printf("s3: cpu %d: running on %d\n", c, sched_getcpu()); bad = 1; }
        if (t.tv_sec < prev.tv_sec || (t.tv_sec == prev.tv_sec && t.tv_nsec < prev.tv_nsec)) { printf("s3: cpu %d: its clock behind\n", c); bad = 1; }
        prev = t;
        work();
    }
    printf("s3: %d CPUs %s\n", n, bad ? "NOT ok" : "ok");
    return bad;
}
EOC
cc -o "$work/cpus" "$work/cpus.c" || exit 1
extra=()
if [[ -n ${GATE:-} ]]; then
  cc -I"$here/../include/uapi" -o "$work/gatepm" "$here/../user/gatepm.c" || exit 1
  extra=("bin/gatepm=$work/gatepm")
  truncate -s 1M "$work/gate.img"; printf 'RAINYDAY-GATE-PM' | dd of="$work/gate.img" conv=notrunc 2>/dev/null
  drive+=(-drive "file=$work/gate.img,format=raw,if=none,id=gate" -device nvme,serial=gate,drive=gate)
fi
if [[ -n ${INPUT:-} ]]; then
  cat > "$work/keydown.c" <<'EOC'
/* keydown CODE: 0 if some /dev/input/eventN has that key down now */
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    int code = argc > 1 ? atoi(argv[1]) : 0;
    for (int i = 0; i < 16; i++) {
        char n[32];
        unsigned char k[KEY_MAX / 8 + 1] = { 0 };
        snprintf(n, sizeof n, "/dev/input/event%d", i);
        int f = open(n, O_RDONLY);
        if (f >= 0 && ioctl(f, EVIOCGKEY(sizeof k), k) >= 0 && k[code / 8] >> code % 8 & 1)
            return 0;
        close(f);
    }
    return 1;
}
EOC
  cc -o "$work/keydown" "$work/keydown.c" || exit 1
  extra+=("bin/keydown=$work/keydown")
fi
cat > "$work/run.sh" <<EOS
#!/bin/ash
mount -t proc proc /proc 2>/dev/null
mkdir -p /sys; mount -t sysfs sysfs /sys
[ -n "${IOMMU:-}" ] && dmesg | grep -i "iommu" | sed 's/^/s3: /'
echo "s3: state [\$(cat /sys/power/state)] mem_sleep [\$(cat /sys/power/mem_sleep)]"
r=0; ok=1
if [ $smp -gt 1 ]; then /bin/cpus spin 1 & spin=\$!; fi
readers=
for dev in $devs; do
  while :; do dd if=/dev/\$dev of=/dev/null bs=4096 count=256 2>/dev/null; done &
  readers="\$readers \$!"
done
if [ -n "${NIC:-}" ]; then
  w=\$(wget -O - http://10.0.2.2:$port/ok.txt 2>/dev/null)
  echo "s3: network before: [\$w]"
  [ "\$w" = "through-the-card" ] || { echo "s3: no network even before"; ok=0; }
fi
if [ -n "${GATE:-}" ]; then
  ready() { i=0; while [ ! -e /tmp/gatepm.ready ] && [ \$i -lt 100 ]; do sleep 0.1; i=\$((i + 1)); done; [ -e /tmp/gatepm.ready ]; }
  /bin/gatepm plain & g=\$!
  ready || { echo "s3: gatepm plain not ready"; ok=0; }
  if echo mem > /sys/power/state; then echo "s3: slept with a driver not handling sleep"; ok=0; fi
  dmesg | grep -q "does not handle sleep" || { echo "s3: no word of the driver not handling sleep"; ok=0; }
  kill \$g; wait \$g 2>/dev/null; rm -f /tmp/gatepm.ready
  echo 1500 > /sys/power/pm_freeze_timeout
  [ "\$(cat /sys/power/pm_freeze_timeout)" = 1500 ] || { echo "s3: pm_freeze_timeout not set"; ok=0; }
  /bin/gatepm noack & g=\$!
  ready || { echo "s3: gatepm noack not ready"; ok=0; }
  t0=\$(cat /proc/uptime | cut -d. -f1)
  if echo mem > /sys/power/state; then echo "s3: slept though a driver did not answer"; ok=0; fi
  t1=\$(cat /proc/uptime | cut -d. -f1)
  echo "s3: called off after \$((t1 - t0)) s"
  sleep 1
  [ -e /tmp/gatepm.calledoff ] || { echo "s3: the driver not told of the call-off"; ok=0; }
  dmesg | grep -q "did not leave it quiet" || { echo "s3: no word of the driver not answering"; ok=0; }
  kill \$g; wait \$g 2>/dev/null; rm -f /tmp/gatepm.ready
  /bin/gatepm run & gate=\$!
  ready || { echo "s3: gatepm run not ready"; ok=0; }
fi
input() {       # (outside, "press" has a key put down, and not let go, and the mouse moved a little)
  m=\$(wc -c < /tmp/mice); echo "s3: press"; i=0
  while { ! /bin/keydown 48 || [ "\$(wc -c < /tmp/mice)" -le "\$m" ]; } && [ \$i -lt 10 ]; do sleep 1; i=\$((i + 1)); done
  /bin/keydown 48 && echo "s3: \$1: the key is down" || { echo "s3: \$1: no key"; ok=0; }
  [ "\$(wc -c < /tmp/mice)" -gt "\$m" ] && echo "s3: \$1: the mouse moves" || { echo "s3: \$1: the mouse is dead"; ok=0; }
  sleep 2
}
[ -n "${INPUT:-}" ] && { cat /dev/input/mice > /tmp/mice & mice=\$!; input before; }
while [ \$r -lt $rounds ]; do
  t0=\$(date +%s)
  echo "s3: round \$r: sleeping"
  if [ "${WAKE:-}" = rtc ] && [ \$r = 0 ]; then
    if echo +172800 > /sys/class/rtc/rtc0/wakealarm 2>/dev/null; then echo "s3: an alarm 2 days ahead taken (QEMU's clock: no day alarm)"; ok=0; echo 0 > /sys/class/rtc/rtc0/wakealarm; fi
    echo +5 > /sys/class/rtc/rtc0/wakealarm || { echo "s3: wakealarm not set"; ok=0; }
    echo "s3: wakealarm [\$(cat /sys/class/rtc/rtc0/wakealarm)] now [\$(cat /sys/class/rtc/rtc0/since_epoch)]"
    if ! echo mem > /sys/power/state; then echo "s3: write failed"; ok=0; break; fi
    [ -z "\$(cat /sys/class/rtc/rtc0/wakealarm)" ] || { echo "s3: the alarm still armed after it went off"; ok=0; }
  elif [ "${WAKE:-}" = rtc ]; then
    if ! rtcwake -d rtc0 -u -m mem -s 5; then echo "s3: rtcwake failed"; ok=0; break; fi
  elif ! echo mem > /sys/power/state; then echo "s3: write failed"; ok=0; break; fi
  t1=\$(date +%s)
  echo "s3: round \$r: back after \$((t1 - t0)) s"
  [ \$((t1 - t0)) -ge 3 ] || { echo "s3: the clock did not move on"; ok=0; }
  a=\$(awk '{printf "%d", \$1 * 100}' /proc/uptime); sleep 1; b=\$(awk '{printf "%d", \$1 * 100}' /proc/uptime)
  echo "s3: sleep 1 took \$(( (b - a) * 10 )) ms"
  [ \$((b - a)) -ge 95 ] && [ \$((b - a)) -le 150 ] || { echo "s3: the timer is off"; ok=0; }
  [ "\$(echo one two three | tr ' ' '\n' | wc -l)" = 3 ] || { echo "s3: pipeline broken"; ok=0; }
  for dev in $devs; do
    w=\$(dd if=/dev/\$dev bs=6 count=1 2>/dev/null)
    echo "s3: disk \$dev: [\$w]"
    [ "\$w" = "word-\$r" ] || { echo "s3: the disk \$dev lost"; ok=0; }
    printf "word-\$((r + 1))" > /tmp/w    # (from a file: a pipe may hand dd half of it, padded out)
    dd if=/tmp/w of=/dev/\$dev bs=512 conv=sync 2>/dev/null; sync
    w=\$(dd if=/dev/\$dev bs=6 count=1 2>/dev/null)
    [ "\$w" = "word-\$((r + 1))" ] || { echo "s3: the disk \$dev's write lost [\$w]"; ok=0; }
  done
  for p in \$readers; do kill -0 \$p 2>/dev/null || { echo "s3: a reader is gone"; ok=0; }; done
  if [ -n "${NIC:-}" ]; then
    w=\$(wget -O - http://10.0.2.2:$port/ok.txt 2>/dev/null)
    echo "s3: network: [\$w]"
    [ "\$w" = "through-the-card" ] || { echo "s3: the card lost"; ok=0; }
  fi
  if [ -n "${GATE:-}" ]; then
    i=0; while [ "\$(cat /tmp/gatepm.resumed 2>/dev/null)" != \$((r + 1)) ] && [ \$i -lt 50 ]; do sleep 0.1; i=\$((i + 1)); done
    echo "s3: gatepm resumed [\$(cat /tmp/gatepm.resumed 2>/dev/null)]"
    [ "\$(cat /tmp/gatepm.resumed 2>/dev/null)" = \$((r + 1)) ] || { echo "s3: the gated device's driver did not set it up again"; ok=0; }
    kill -0 \$gate 2>/dev/null || { echo "s3: gatepm is gone"; ok=0; }
  fi
  if [ $smp -gt 1 ]; then
    /bin/cpus check $smp || ok=0
    kill -0 \$spin 2>/dev/null || { echo "s3: the process on CPU 1 is gone"; ok=0; }
  fi
  if [ -n "${INPUT:-}" ]; then
    if /bin/keydown 48; then echo "s3: the key still counts as down"; ok=0; fi
    input "round \$r"
  fi
  echo "s3: type a line"
  read -t 20 line || line=
  echo "s3: read [\$line]"
  [ "\$line" = "typed-\$r" ] || { echo "s3: serial input lost"; ok=0; }
  r=\$((r + 1))
done
[ $smp -gt 1 ] && kill \$spin
[ -n "\$readers" ] && kill \$readers
[ -n "${GATE:-}" ] && kill \$gate
[ -n "${INPUT:-}" ] && kill \$mice
[ \$ok = 1 ] && echo "s3test: guest ok"
echo S3-DONE
/bin/off
EOS
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/off=$work/poweroff" "bin/cpus=$work/cpus" "${extra[@]}" >/dev/null
machine=(-machine "${MACHINE:-pc}")
[[ -n ${IOMMU:-} ]] && machine=(-machine q35,kernel-irqchip=split -device intel-iommu,intremap=on)
nic=(-nic none)
if [[ -n ${NIC:-} ]]; then
  nic=(-nic "user,model=$NIC")
  [[ $NIC == virtio1 ]] && nic=(-netdev user,id=n0 -device virtio-net-pci,netdev=n0,disable-legacy=on)
  mkdir -p "$work/www"; echo through-the-card > "$work/www/ok.txt"
  python3 -I -m http.server --bind 127.0.0.1 --directory "$work/www" "$port" >/dev/null 2>&1 &
  web=$!
  trap 'kill $web 2>/dev/null; rm -r -f "$work"' EXIT
fi
timeout 180 "qemu-system-${arch/i686/i386}" -enable-kvm "${machine[@]}" -smp "$smp" -kernel "$kernel" -m 512M \
  -chardev "socket,id=ser,path=$work/serial,server=on,wait=off,logfile=$work/console" -serial chardev:ser \
  -display none -no-reboot "${nic[@]}" "${drive[@]}" \
  -qmp "unix:$work/qmp,server,nowait" -initrd "$work/root.cpio" -append "${NIC:+ip=10.0.2.15::10.0.2.2:255.255.255.0::eth0:off }${GATE:+vfio-pci.ids=1b36:0010 }${CMDLINE:-}" </dev/null >/dev/null 2>&1 &
vm=$!
python3 -I - "$work" "$rounds" "${WAKE:-qmp}" <<'EOP' > "$work/qmp.log"
import socket, sys, time, json
w, rounds, how = sys.argv[1], int(sys.argv[2]), sys.argv[3]
def log():
    try: return open(w + '/console', 'rb').read()
    except FileNotFoundError: return b''
def connect(p):
    for _ in range(100):
        try:
            s = socket.socket(socket.AF_UNIX); s.connect(p); return s
        except OSError: time.sleep(0.1)
q = connect(w + '/qmp'); ser = connect(w + '/serial')
import threading
def drain():
    while True:
        try:
            if not ser.recv(4096): return
        except OSError: return
threading.Thread(target=drain, daemon=True).start()
f = q.makefile('rw'); f.readline()
events, replies = [], []
def reader():
    for line in f:
        r = json.loads(line)
        (events.append(r['event']) if 'event' in r else replies.append(r))
threading.Thread(target=reader, daemon=True).start()
def pump(t=0.05): time.sleep(t)
one = threading.Lock()
def cmd(c, **a):
    with one:
        n = len(replies)
        f.write(json.dumps({'execute': c, 'arguments': a}) + '\n'); f.flush()
        while len(replies) <= n: time.sleep(0.02)
        print(c, replies[n], flush=True); return replies[n]
cmd('qmp_capabilities')
def hand():                             # (INPUT=1: at each "press" a key put down, the mouse moved for a second)
    pressed = 0
    while True:
        time.sleep(0.1)
        if log().count(b's3: press') == pressed: continue
        pressed += 1
        cmd('input-send-event', events=[{'type': 'key', 'data': {'down': True, 'key': {'type': 'qcode', 'data': 'b'}}}])
        for _ in range(5):
            cmd('input-send-event', events=[{'type': 'rel', 'data': {'axis': 'x', 'value': 3}}])
            time.sleep(0.2)
threading.Thread(target=hand, daemon=True).start()
woke = 0
for r in range(rounds):
    for _ in range(600):
        pump()
        if events.count('SUSPEND') > r or b'S3-DONE' in log(): break
    if events.count('SUSPEND') <= r: break
    print('qmp: suspended', r, flush=True)
    if how == 'rtc':                    # (its alarm: QEMU says WAKEUP by itself)
        for _ in range(300):
            if events.count('WAKEUP') > r: break
            time.sleep(0.1)
        if events.count('WAKEUP') <= r:
            print('qmp: no wakeup by the alarm', flush=True); break
    else:
        time.sleep(4)
        cmd('system_wakeup')
    for _ in range(300):
        if log().count(b's3: type a line') > r or b'S3-DONE' in log(): break
        time.sleep(0.1)
    time.sleep(0.5)
    ser.sendall(b'typed-%d\n' % r)
    woke += 1
print('events', events, flush=True)
print('qmp: woke %d of %d' % (woke, rounds), flush=True)
for _ in range(300):
    if b'S3-DONE' in log(): break
    time.sleep(0.1)
EOP
wait "$vm"; rc=$?
cat "$work/console" "$work/qmp.log"
ok=1
grep -aq 's3test: guest ok' "$work/console" || ok=0
grep -q "^qmp: woke $rounds of $rounds" "$work/qmp.log" || { echo "s3test: not every round slept and woke"; ok=0; }
grep -aq '^aml: ' "$work/console" && { echo "s3test: AML errors"; ok=0; }
(( rc == 0 )) || { echo "s3test: no soft off (QEMU status $rc)"; ok=0; }
(( ok )) && echo "s3test: ok" || { echo "s3test: FAIL"; exit 1; }
