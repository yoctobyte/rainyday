#!/usr/bin/env python3
"""Sample a test VM's CPUs through its qemu monitor (rulswtest's VMMON=path): every
INTERVAL s each vCPU's RIP and privilege level, one line per sample, until the VM is
gone. For a program that spins in user space without system calls (0153): place the
RIPs with the process's maps (apps-check APPS_MAPS_AT=N).
    tools/vm-rip-sample.py SOCKET OUT [INTERVAL]"""
import os, re, socket, sys, time
sock, out = sys.argv[1], sys.argv[2]
interval = float(sys.argv[3]) if len(sys.argv) > 3 else 5
seen = False
t0 = time.time()
with open(out, 'w') as f:
    while True:
        if not os.path.exists(sock):
            if seen or time.time() - t0 > 600:
                break
            time.sleep(1)
            continue
        try:
            s = socket.socket(socket.AF_UNIX)
            s.settimeout(3)
            s.connect(sock)
            seen = True
            s.sendall(b'info registers -a\n')
            data = b''
            end = time.time() + 2
            while time.time() < end:
                try:
                    d = s.recv(65536)
                except socket.timeout:
                    break
                if not d:
                    break
                data += d
            s.close()
        except OSError:
            if seen:
                break
            time.sleep(1)
            continue
        txt = data.decode('latin-1')
        rips = re.findall(r'RIP=([0-9a-f]+)', txt)
        cpls = re.findall(r'CPL=(\d)', txt)
        f.write('%.0f %s\n' % (time.time() - t0, ' '.join('%s/%s' % rc for rc in zip(rips, cpls))))
        f.flush()
        time.sleep(interval)
