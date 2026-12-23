#!/usr/bin/env python3
"""tools/installtest.py ISO [CASE...]: the live image and rainyday-install, in QEMU.

Each case starts the live image, installs onto an empty disk from it, then starts
that disk by BIOS and by UEFI: a login, the network, a file written just before
power-off (no sync) right afterwards on the host, the filesystem clean.
Cases: MEDIUM-FIRMWARE-DISK, by default
  cd-bios-sata cd-uefi-nvme usb-bios-usb usb-uefi-sata
MEDIUM cd or usb, FIRMWARE bios or uefi, DISK sata, nvme or usb. JOBS=2 cases at
a time (2 CPUs, 1 GB each). WORK=DIR for the disks (sparse, 3 GB each), KEEP=1.
UEFI starts of the medium need an ISO made where GRUB has its x86_64-efi files.
Needs KVM, OVMF, e2fsprogs, sfdisk, xorriso. Prints "installtest: PASS" or what failed."""
import concurrent.futures
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

OVMF = "/usr/share/OVMF/OVMF_%s_4M.fd"
SPEED = float(os.environ.get("SLOW", "1"))      # SLOW=2: twice the patience
DISKS = {"sata": "sda", "nvme": "nvme0n1", "usb": None}


class Fail(Exception):
    pass


def clean(s):
    return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", s).replace("\r", "")


class VM:
    def __init__(self, work, name, firmware, drives):
        self.log, self.sock = "", os.path.join(work, name + ".sock")
        a = ["qemu-system-x86_64", "-enable-kvm", "-cpu", "host", "-machine", "q35", "-m", "1G", "-smp", "2",
             "-display", "none", "-monitor", "none", "-no-reboot", "-serial", "unix:%s,server,nowait" % self.sock,
             "-nic", "user,model=e1000e", "-device", "qemu-xhci,id=x", "-device", "usb-kbd,bus=x.0"]
        if firmware == "uefi":
            v = os.path.join(work, name + ".vars")
            shutil.copy(OVMF % "VARS", v)
            a += ["-drive", "if=pflash,format=raw,readonly=on,file=" + OVMF % "CODE",
                  "-drive", "if=pflash,format=raw,file=" + v]
        for i, (kind, path, opts) in enumerate(drives):
            dev = {"cd": "ide-cd,bus=ide.%d" % i, "sata": "ide-hd,bus=ide.%d" % i,
                   "nvme": "nvme,serial=t%d" % i, "usb": "usb-storage,bus=x.0"}[kind]
            a += ["-drive", "if=none,id=d%d,format=raw,file=%s%s" % (i, path, opts),
                  "-device", "%s,drive=d%d,bootindex=%d" % (dev, i, i)]
        self.p = subprocess.Popen(a, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        self.s, self.t0 = socket.socket(socket.AF_UNIX), time.time()
        for _ in range(100):
            try:
                self.s.connect(self.sock)
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise Fail("QEMU did not start: " + self.p.stderr.read().decode()[-300:])
        self.s.settimeout(0.5)

    def wait(self, pattern, seconds, start=0):
        end = time.time() + seconds * SPEED
        while time.time() < end:
            try:
                b = self.s.recv(65536)
                if not b:
                    break
                self.log += b.decode(errors="replace")
            except socket.timeout:
                pass
            m = re.search(pattern, clean(self.log[start:]))
            if m:
                return m
        raise Fail("no %r after %.0f s; the end of its console:\n%s" % (pattern, time.time() - self.t0,
                                                                          clean(self.log)[-900:]))

    def run(self, cmd, seconds=30):
        """what cmd printed; it must succeed"""
        n = len(self.log)
        self.s.sendall(("echo B''EGIN; %s; echo E''ND=$?=\n" % cmd).encode())
        m = self.wait(r"BEGIN\n((?:.*\n)*?)(?:.*)END=(\d+)=", seconds, n)
        if m.group(2) != "0":
            raise Fail("%s: exit %s\n%s" % (cmd, m.group(2), m.group(1)[-600:]))
        return m.group(1)

    def off(self):
        self.s.sendall(b"poweroff\n")
        try:
            self.p.wait(40 * SPEED)
        except subprocess.TimeoutExpired:
            raise Fail("no power-off:\n" + clean(self.log)[-400:])

    def kill(self):
        self.p.kill()
        self.p.wait()
        self.s.close()


def on_disk(work, disk, name, kernel):
    """the installed root on the host: e2fsck, the kernel the image's, and the file's sum as
    written and as read"""
    o = subprocess.run(["sfdisk", "-J", disk], check=True, capture_output=True, text=True).stdout
    part = json.loads(o)["partitiontable"]["partitions"][2]
    p = os.path.join(work, name + ".p3")
    subprocess.run(["dd", "if=" + disk, "of=" + p, "bs=1M", "iflag=skip_bytes,count_bytes", "conv=sparse",
                    "skip=%d" % (part["start"] * 512), "count=%d" % (part["size"] * 512)], check=True, capture_output=True)
    f = subprocess.run(["e2fsck", "-fn", p], capture_output=True, text=True)
    if f.returncode:
        raise Fail("e2fsck after %s: %s" % (name, f.stdout[-500:]))
    cat = lambda x: subprocess.run(["debugfs", "-R", "cat " + x, p], capture_output=True).stdout
    said, real = cat("/keep.md5").split()[:1], subprocess.run(["md5sum"], input=cat("/keep"), capture_output=True).stdout.split()[:1]
    if cat("/boot/rainyday.elf") != kernel:
        raise Fail("the installed kernel is not the one the image starts")
    os.unlink(p)
    if not said or said != real:
        raise Fail("after %s: the file's sum is %s, not %s" % (name, real, said))


def case(work, iso, spec, kernel):
    medium, firmware, kind = spec.split("-")
    disk, notes = os.path.join(work, spec + ".img"), []
    with open(disk, "wb") as f:
        f.truncate(3 << 30)
    vm = VM(work, spec + "-live", firmware, [(medium, iso, ",readonly=on" if medium == "cd" else ",snapshot=on"), (kind, disk, "")])
    try:
        vm.wait(r"rainyday-live:~ ?#", 90)
        notes.append("live %.0f s" % (time.time() - vm.t0))
        dev = DISKS[kind]
        for _ in range(20):                     # (USB disks come when usbhid has found them)
            sizes = vm.run("cd /sys/block; for d in *; do echo $d $(cat $d/size); done; cd")
            m = re.search(r"^(%s) %d$" % (dev or r"nbd\d", (3 << 30) // 512), sizes, re.M)
            if m:
                break
            time.sleep(1)
        else:
            raise Fail("the disk is not there:\n" + sizes)
        n = len(vm.log)
        vm.s.sendall(("rainyday-install %s\n" % m.group(1)).encode())
        vm.wait(r"Type yes to go on: ", 15, n)
        vm.s.sendall(b"no\n")
        vm.wait(r"nothing done", 10, n)
        vm.run("RAINYDAY_INSTALL_YES=yes RAINYDAY_INSTALL_PASSWORD=keep rainyday-install " + m.group(1), 150)
        vm.off()
    finally:
        vm.kill()
    for fw in ("bios", "uefi"):
        name = "%s-%s" % (spec, fw)
        vm = VM(work, name, fw, [(kind, disk, "")])
        try:
            vm.wait(r"login: ", 90)
            notes.append("%s %.0f s" % (fw, time.time() - vm.t0))
            vm.s.sendall(b"root\n")
            vm.wait(r"rainyday:~ ?#", 15)
            vm.run("grep -q ' / ext4 ' /proc/mounts; n=0; until ping -c1 10.0.2.2 > /dev/null || [ $n = 20 ]; do n=$((n+1)); sleep 1; done; [ $n != 20 ]", 45)
            vm.run("dd if=/dev/urandom of=/keep bs=1M count=40 2> /dev/null; md5sum < /keep > /keep.md5", 60)
            vm.off()
        finally:
            vm.kill()
        on_disk(work, disk, name, kernel)
    os.unlink(disk)
    return ", ".join(notes)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    iso = os.path.realpath(sys.argv[1])
    cases = sys.argv[2:] or ["cd-bios-sata", "cd-uefi-nvme", "usb-bios-usb", "usb-uefi-sata"]
    for c in cases:
        if not re.fullmatch(r"(cd|usb)-(bios|uefi)-(sata|nvme|usb)", c):
            sys.exit("installtest: no such case: " + c)
    work = os.environ.get("WORK") or tempfile.mkdtemp(prefix="rainyday-install.")
    os.makedirs(work, exist_ok=True)
    k = os.path.join(work, "kernel")
    subprocess.run(["xorriso", "-osirrox", "on", "-indev", iso, "-extract", "/boot/rainyday.elf", k], check=True, capture_output=True)
    with open(k, "rb") as f:
        kernel = f.read()
    os.unlink(k)
    bad = 0
    with concurrent.futures.ThreadPoolExecutor(int(os.environ.get("JOBS", "2"))) as ex:
        jobs = {ex.submit(case, work, iso, c, kernel): c for c in cases}
        for j in concurrent.futures.as_completed(jobs):
            try:
                print("installtest: %s ok (%s)" % (jobs[j], j.result()), flush=True)
            except Exception as e:
                bad += 1
                print("installtest: %s FAILED: %s" % (jobs[j], e), flush=True)
    if not os.environ.get("WORK") and os.environ.get("KEEP") != "1":
        shutil.rmtree(work)
    print("installtest: " + ("PASS" if not bad else "FAIL"))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
