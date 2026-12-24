#!/bin/bash
# Lines that arrive on the serial console in one burst come back in order
# (reported 12-24: neighbouring characters swapped at 4 CPUs): boots KERNEL
# with user/serialrxtest at SMP CPUs (default 4), sends it five 147-byte
# lines, each in one write, and checks what it read. Prints
# "serialrxtest: ok".
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:-$here/../kernel/build/gcc/rainyday.elf}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-serialrx.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
WORK=$work KEEP=1 TIMEOUT=60 QEMU_EXTRA="-smp ${SMP:-4}" \
  SERIAL="-chardev socket,id=s0,path=$work/ser,server=on,wait=off,mux=on,logfile=$work/console -serial chardev:s0" \
  "$here/units.sh" "$kernel" serialrxtest > "$work/units.out" 2>&1 &
python3 -I - "$work" <<'PYEOF'
import socket, sys, time
w = sys.argv[1]
for _ in range(600):
    try:
        ser = socket.socket(socket.AF_UNIX); ser.connect(w + "/ser"); break
    except OSError: time.sleep(0.1)
else:
    sys.exit("serialrxtest: FAIL no socket")
ser.settimeout(0.2)
got = b""
def wait_for(t, secs=30):
    global got
    end = time.time() + secs
    while time.time() < end:
        try:
            d = ser.recv(65536)
            if d: got += d
        except socket.timeout: pass
        if t.encode() in got: return True
    return False
if not wait_for("serialrxtest: ready", 40):
    sys.exit("serialrxtest: FAIL the guest did not start\n" + got.decode(errors="replace")[-2000:])
pat = b"abcdefghijklmnopqrstuvwxyz0123456789"
line = pat * 4 + b"xyz\r"
for i in range(5):
    ser.sendall(line)
    if not wait_for("serialrxtest: line %d " % i, 10):
        break
wait_for("serialrxtest: ok", 5) or wait_for("serialrxtest: FAILED", 5)
out = got.decode(errors="replace")
for l in out.splitlines():
    if l.startswith("serialrxtest:"):
        print(l)
sys.exit(0 if "serialrxtest: ok" in out else 1)
PYEOF
r=$?
wait
exit $r
