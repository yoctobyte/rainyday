#!/usr/bin/env python3
# serdrive.py SOCK TIMEOUT [WAIT_FOR SEND]... : drive a VM's serial line on a
# Unix socket (QEMU -serial unix:...,server; VirtualBox --uartmode1 server):
# wait for each text, then send the next (\r for Enter); print everything.
# Ends at TIMEOUT seconds, or when the VM closes the line.
import socket, sys, time, re
sock, total = sys.argv[1], float(sys.argv[2])
steps = sys.argv[3:]
s = socket.socket(socket.AF_UNIX)
for i in range(100):
    try: s.connect(sock); break
    except Exception: time.sleep(0.2)
s.settimeout(0.5)
buf = b""
end = time.time() + total
def pump():
    global buf
    try:
        d = s.recv(65536)
        if not d:
            return False
        if d:
            sys.stdout.write(d.decode(errors="replace")); sys.stdout.flush(); buf += d
    except socket.timeout:
        pass
    except OSError:
        return False
    return True
for i in range(0, len(steps), 2):
    want, send = steps[i], steps[i + 1]
    while want.encode() not in buf and time.time() < end:
        pump()
    if want.encode() not in buf:
        print("\n[serdrive: timed out waiting for %r]" % want); sys.exit(1)
    buf = buf[buf.index(want.encode()) + len(want):]
    time.sleep(0.5)
    s.send(send.encode().decode('unicode_escape').encode())
while time.time() < end and pump():
    pass
