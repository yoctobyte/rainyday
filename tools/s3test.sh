#!/usr/bin/env bash
# Rainyday suspend to RAM (ACPI S3, ticket 0067): the guest writes "mem" to
# /sys/power/state; QEMU says SUSPEND; after a few seconds QMP's
# system_wakeup wakes it (the firmware, then the kernel's waking vector);
# the write returns, and the guest checks it still works: the timer (a
# sleep), the realtime clock moved on by the time asleep, a pipeline, the
# serial line's input (a line typed in after the wake), then powers off.
#   tools/s3test.sh KERNEL.elf BUSYBOX      (MACHINE=pc|q35, ROUNDS=n: default pc, 2)
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:?usage: s3test.sh KERNEL BUSYBOX}
bb=${2:?busybox}
rounds=${ROUNDS:-2}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-s3.XXXXXX")
trap 'rm -r -f "$work"' EXIT
printf '#include <sys/reboot.h>\n#include <unistd.h>\nint main(void) { sync(); return reboot(RB_POWER_OFF); }\n' > "$work/off.c"
gcc -O2 -static -o "$work/poweroff" "$work/off.c" || exit 1
cat > "$work/run.sh" <<EOS
#!/bin/ash
mount -t proc proc /proc 2>/dev/null
mkdir -p /sys; mount -t sysfs sysfs /sys
echo "s3: state [\$(cat /sys/power/state)] mem_sleep [\$(cat /sys/power/mem_sleep)]"
r=0; ok=1
while [ \$r -lt $rounds ]; do
  t0=\$(date +%s)
  echo "s3: round \$r: sleeping"
  if ! echo mem > /sys/power/state; then echo "s3: write failed"; ok=0; break; fi
  t1=\$(date +%s)
  echo "s3: round \$r: back after \$((t1 - t0)) s"
  [ \$((t1 - t0)) -ge 3 ] || { echo "s3: the clock did not move on"; ok=0; }
  a=\$(awk '{printf "%d", \$1 * 100}' /proc/uptime); sleep 1; b=\$(awk '{printf "%d", \$1 * 100}' /proc/uptime)
  echo "s3: sleep 1 took \$(( (b - a) * 10 )) ms"
  [ \$((b - a)) -ge 95 ] && [ \$((b - a)) -le 150 ] || { echo "s3: the timer is off"; ok=0; }
  [ "\$(echo one two three | tr ' ' '\n' | wc -l)" = 3 ] || { echo "s3: pipeline broken"; ok=0; }
  echo "s3: type a line"
  read -t 20 line || line=
  echo "s3: read [\$line]"
  [ "\$line" = "typed-\$r" ] || { echo "s3: serial input lost"; ok=0; }
  r=\$((r + 1))
done
[ \$ok = 1 ] && echo "s3test: guest ok"
echo S3-DONE
/bin/off
EOS
"$here/mkroot-busybox.sh" "$work/root.cpio" "$bb" "$work/run.sh" "bin/off=$work/poweroff" >/dev/null
timeout 180 qemu-system-x86_64 -enable-kvm -machine "${MACHINE:-pc}" -smp 1 -kernel "$kernel" -m 512M \
  -chardev "socket,id=ser,path=$work/serial,server=on,wait=off,logfile=$work/console" -serial chardev:ser \
  -display none -no-reboot -nic none \
  -qmp "unix:$work/qmp,server,nowait" -initrd "$work/root.cpio" -append "${CMDLINE:-}" </dev/null >/dev/null 2>&1 &
vm=$!
python3 -I - "$work" "$rounds" <<'EOP' > "$work/qmp.log"
import socket, sys, time, json
w, rounds = sys.argv[1], int(sys.argv[2])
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
def cmd(c, **a):
    n = len(replies)
    f.write(json.dumps({'execute': c, 'arguments': a}) + '\n'); f.flush()
    while len(replies) <= n: time.sleep(0.02)
    print(c, replies[n], flush=True); return replies[n]
cmd('qmp_capabilities')
woke = 0
for r in range(rounds):
    for _ in range(600):
        pump()
        if events.count('SUSPEND') > r or b'S3-DONE' in log(): break
    if events.count('SUSPEND') <= r: break
    print('qmp: suspended', r, flush=True)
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
