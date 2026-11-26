#!/bin/bash
# Magic SysRq from the keyboard and the serial console (ticket 0062):
# boots KERNEL with user/sysrqwait, then through QEMU's monitor presses
# Alt+SysRq+T (the PS/2 keyboard), through the serial line sends a BREAK
# (the mux's Ctrl-A b) and W, a plain W (no SysRq), and under the default
# mask Alt+SysRq+T again (refused). Prints "sysrqcheck: ok".
here=$(cd "$(dirname "$0")" && pwd)
kernel=${1:-$here/../kernel/build/gcc/rainyday.elf}
work=$(mktemp -d "${TMPDIR:-/tmp}/rainyday-sysrq.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
WORK=$work KEEP=1 TIMEOUT=60 \
  SERIAL="-chardev socket,id=s0,path=$work/ser,server=on,wait=off,mux=on,logfile=$work/console -serial chardev:s0" \
  QEMU_EXTRA="-monitor unix:$work/mon,server=on,wait=off" \
  "$here/units.sh" "$kernel" sysrqwait > "$work/units.out" 2>&1 &
python3 -I - "$work" <<'PYEOF'
import socket, sys, time, os
w = sys.argv[1]
def conn(p):
    for _ in range(600):
        try:
            s = socket.socket(socket.AF_UNIX); s.connect(p); return s
        except OSError: time.sleep(0.1)
    sys.exit("sysrqcheck: FAIL no socket " + p)
ser, mon = conn(w + "/ser"), conn(w + "/mon")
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
bad = 0
def check(what, ok):
    global bad
    if not ok:
        print("sysrqcheck: FAIL " + what); bad += 1
if not wait_for("sysrqwait: ready", 40): sys.exit("sysrqcheck: FAIL the guest did not start\n" + got.decode(errors="replace")[-2000:])
mon.sendall(b"sendkey alt-sysrq-t\n")
check("keyboard Alt+SysRq+T", wait_for("sysrq: show-task-states", 5) and wait_for("sysrqwait", 2))
mark = len(got)
ser.sendall(b"w")                      # (no BREAK: the console's)
time.sleep(1)
check("a plain w is not SysRq", b"show-blocked-tasks" not in got[mark:])
ser.sendall(b"\x01b"); time.sleep(0.5); ser.sendall(b"w")
check("serial BREAK then w", wait_for("sysrq: show-blocked-tasks", 5))
check("the guest masks", wait_for("sysrqwait: masked", 15))
mon.sendall(b"sendkey alt-sysrq-t\n")
check("the mask refuses t", wait_for("This sysrq operation is disabled", 5))
wait_for("UNITS-DONE", 15)
mon.sendall(b"quit\n")
if bad: print(got.decode(errors="replace")[-3000:])
else: print("sysrqcheck: ok")
sys.exit(1 if bad else 0)
PYEOF
r=$?
wait
exit $r
