#!/usr/bin/env python3
"""archtest.sh's hand on the hotplug slot: at the guest's HOT-ADD N in LOG a
virtio disk (IMAGE) goes into port p4 by QMP, at HOT-DEL N it is asked back.
  archhot.py QMP-SOCKET LOG IMAGE"""
import json, os, re, socket, sys, time

path, log, image = sys.argv[1:]
end = time.time() + int(os.environ.get("TIMEOUT") or 90)       # (archtest.sh's, for the whole run)
while True:
    try:
        s = socket.socket(socket.AF_UNIX)
        s.connect(path)
        break
    except OSError:
        if time.time() > end:
            sys.exit("archhot: no QMP")
        time.sleep(0.1)
f = s.makefile("rw")
gone = set()


def line():
    t = f.readline()
    if not t:
        sys.exit(0)                     # QEMU has ended
    m = json.loads(t)
    if m.get("event") == "DEVICE_DELETED":
        gone.add(m["data"].get("device"))
    return m


def cmd(name, **args):
    f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
    f.flush()
    while True:
        m = line()
        if "return" in m or "error" in m:
            if "error" in m:
                print("archhot:", name, m["error"], file=sys.stderr)
            return


def wait_for(word):
    while time.time() < end:
        if re.search(rb"^" + word.encode() + rb"\r?$", open(log, "rb").read(), re.M):
            return
        time.sleep(0.1)
    sys.exit("archhot: never " + word)


line()                                  # the greeting
cmd("qmp_capabilities")
for i in "12":
    wait_for("HOT-ADD " + i)
    cmd("blockdev-add", driver="raw", **{"node-name": "hot" + i, "file": {"driver": "file", "filename": image}})
    cmd("device_add", driver="virtio-blk-pci", id="h" + i, bus="p4", drive="hot" + i)
    wait_for("HOT-DEL " + i)
    cmd("device_del", id="h" + i)
    while "h" + i not in gone:
        line()
    cmd("blockdev-del", **{"node-name": "hot" + i})
