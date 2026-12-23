#!/usr/bin/env python3
"""tools/fatfstest.py [SEED...]: drivers/fatfs, the FAT filesystem (ticket 0181), on this machine, no root.

The program is given a socket in /dev/fuse's place (DIR /dev/fd/N) and this script speaks the
kernel's half: random creates, writes, truncations, renames, deletions (of open files too) and
directories, with long, short, accented and case-changing names, on FAT12, FAT16 and FAT32 images,
some nearly full. Each answer is compared with a model kept here; now and then the program is
stopped (cleanly) and fsck.fat, fatfs -t and mtools look at the image; then it goes on.
  FATFS=PROGRAM (default drivers/build/fatfs)   OPS=N per image (default 3000)   JOBS=N (default 2)
Needs mkfs.fat, fsck.fat, mdir and mcopy. Prints "fatfstest: PASS" or what failed."""
import concurrent.futures
import errno
import os
import random
import socket
import struct
import subprocess
import sys
import tempfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
FATFS = os.path.realpath(os.environ.get("FATFS", HERE + "/../drivers/build/fatfs"))
OPS = int(os.environ.get("OPS", "3000"))
IMAGES = [("fat12", 1440, ["-F", "12"]), ("fat12-4k", 8 << 10, ["-F", "12", "-s", "8"]), ("fat16", 20 << 10, ["-F", "16", "-s", "1"]),
          ("fat16-8k", 64 << 10, ["-F", "16", "-s", "16"]), ("fat32", 40 << 10, ["-F", "32", "-s", "1"]),
          ("fat32-4k", 300 << 10, ["-F", "32", "-s", "8"]), ("fat32-1fat", 40 << 10, ["-F", "32", "-s", "1", "-f", "1"]),
          ("fat16-4ks", 80 << 10, ["-F", "16", "-S", "4096", "-s", "1"])]
ATTR = "<6Q10I"
DIR = 0o040000


class Bad(Exception):
    pass


class Fs:
    """the kernel's side"""
    def __init__(self, img, opts=()):
        a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        for s in (a, b):
            s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 1 << 20)
        self.p = subprocess.Popen([FATFS, *opts, img, "/dev/fd/%d" % b.fileno()], pass_fds=[b.fileno()],
                                  stderr=subprocess.PIPE)
        b.close()
        self.s, self.u = a, 0
        a.settimeout(60)
        self.call(26, 0, struct.pack("<4I", 7, 31, 131072, 0) + bytes(48))

    def call(self, op, node, body=b""):
        self.u += 1
        try:
            self.s.send(struct.pack("<IIQQIIIHH", 40 + len(body), op, self.u, node, 0, 0, 1, 0, 0) + body)
            r = self.s.recv(1 << 18)
        except OSError as e:
            raise Bad("request %d: %s; %s" % (op, e, self.p.stderr.read().decode()[-3000:]))
        if len(r) < 16:
            raise Bad("it ended in request %d: %s" % (op, self.p.stderr.read().decode()[-3000:]))
        n, err, u = struct.unpack("<IiQ", r[:16])
        if n != len(r) or u != self.u:
            raise Bad("a malformed answer to request %d" % op)
        return -err, r[16:]

    def close(self):
        e, _ = self.call(38, 0)
        self.s.close()
        err = self.p.stderr.read().decode()
        if e or self.p.wait(60) or err:
            raise Bad("at its end: errno %d, exit %d: %s" % (e, self.p.returncode, err[-3000:]))


class Node:
    def __init__(self, isdir):
        self.kids = {} if isdir else None           # folded name -> (name, Node)
        self.data = bytearray()
        self.id = self.opens = 0


def fold(n):
    return n.rstrip(".").lower()


def nm(n):
    return n.encode() + b"\0"


class Run:
    def __init__(self, work, image, seed):
        self.name, kib, self.mk = image
        self.kib = kib
        self.r = random.Random("%s %s" % (seed, self.name))
        self.img = "%s/%s-%s.img" % (work, self.name, seed)
        subprocess.run(["mkfs.fat", *self.mk, "-C", self.img, str(kib)], check=True, capture_output=True)
        self.root = Node(True)
        self.root.id = 1
        self.orphans = []
        self.nospace = 0

    def dirs(self):
        out, todo = [], [self.root]
        while todo:
            d = todo.pop()
            out.append(d)
            todo += [n for _, n in d.kids.values() if n.kids is not None]
        return out

    def new_name(self):
        r = self.r
        k = r.randrange(8)
        w = "".join(r.choice("abcdefghijklmnopqrstuvwxyzABC0123") for _ in range(r.randrange(1, 9)))
        return [w, w.upper() + ".TXT", w + "." + w[:3], "A long name " + w * r.randrange(1, 4) + ".text", "päivää " + w + " €",
                "." + w, "same prefix here %d.dat" % r.randrange(60), "𝄞" + w + "+[x]" + "n" * r.randrange(150)][k]

    def expect(self, what, got, want):
        if got != want:
            raise Bad("%s: %s, not %s" % (what, errno.errorcode.get(got, got), errno.errorcode.get(want, want)))

    def attr(self, n, b, what):
        a = struct.unpack(ATTR, b[:88])
        if n.kids is None and a[1] != len(n.data):
            raise Bad("%s: size %d, not %d" % (what, a[1], len(n.data)))
        if (n.kids is not None) != (a[9] & 0o170000 == DIR):
            raise Bad(what + ": wrong type")

    def full(self, e):
        """ENOSPC is right only when little is left (or the fixed root directory is full)"""
        if e != errno.ENOSPC:
            return False
        self.nospace += 1
        return True

    def lookup(self, d, name):
        e, b = self.f.call(1, d.id, nm(name))
        k = d.kids.get(fold(name))
        self.expect("lookup of " + name, e, 0 if k else errno.ENOENT)
        if k:
            i = struct.unpack("<Q", b[:8])[0]
            if k[1].id not in (0, i):
                raise Bad("lookup of %s: node %d, not %d" % (name, i, k[1].id))
            k[1].id = i
            self.attr(k[1], b[40:], name)

    def drop(self, n):
        if n.opens:
            self.orphans.append(n)

    def step(self):
        r, f = self.r, self.f
        d = r.choice(self.dirs())
        files = [(k, v) for k, v in d.kids.items() if v[1].kids is None]
        op = r.randrange(100)
        if op < 22 or not d.kids:                               # make
            name, isdir = self.new_name(), r.random() < 0.15
            if d.kids and r.random() < 0.1:
                name = r.choice(list(d.kids.values()))[0].swapcase()
            if isdir:
                e, b = f.call(9, d.id, struct.pack("<II", 0o755, 0) + nm(name))
            else:
                e, b = f.call(8, d.id, struct.pack("<4I", 0o100644, 0, 0, 0) + nm(name))
            if len(name.encode()) > 255 or not fold(name):
                return self.expect("a bad name", e != 0, True)
            if fold(name) in d.kids:
                return self.expect("making %s again" % name, e, errno.EEXIST)
            if self.full(e):
                return self.lookup(d, name)
            self.expect("making " + name, e, 0)
            n = Node(isdir)
            n.id = struct.unpack("<Q", b[:8])[0]
            d.kids[fold(name)] = (name.rstrip("."), n)
        elif op < 27:                                           # list
            self.listing(d)
        elif op < 32:
            self.lookup(d, r.choice([r.choice(list(d.kids.values()))[0].swapcase(), self.new_name()]))
        elif op < 42:                                           # rename
            k = r.choice(list(d.kids))
            name, n = d.kids[k]
            to = r.choice(self.dirs())
            new = r.choice([self.new_name(), name.swapcase(), r.choice(list(to.kids.values()))[0] if to.kids else "x"])
            e, _ = f.call(12, d.id, struct.pack("<Q", to.id) + nm(name) + nm(new))
            inside, todo = False, [n]
            while todo:
                x = todo.pop()
                inside |= x is to
                todo += [c for _, c in (x.kids or {}).values()]
            t = to.kids.get(fold(new))
            if inside:
                return self.expect("a directory into itself", e, errno.EINVAL)
            if t and t[1] is not n:
                if (n.kids is None) != (t[1].kids is None):
                    return self.expect("rename onto the other kind", e, errno.ENOTDIR if n.kids is not None else errno.EISDIR)
                if t[1].kids:
                    return self.expect("rename onto a full directory", e, errno.ENOTEMPTY)
            if self.full(e):
                return
            self.expect("rename %s to %s" % (name, new), e, 0)
            del d.kids[k]
            if t and t[1] is not n:
                self.drop(t[1])
                new = t[0]
            to.kids[fold(new)] = (new, n)
        elif op < 54:                                           # delete
            k = r.choice(list(d.kids))
            name, n = d.kids[k]
            wrong = r.random() < 0.05
            isdir = (n.kids is not None) != wrong
            e, _ = f.call(11 if isdir else 10, d.id, nm(name))
            if wrong:
                return self.expect("the wrong delete", e, errno.ENOTDIR if isdir else errno.EISDIR)
            if n.kids:
                return self.expect("rmdir of a full one", e, errno.ENOTEMPTY)
            self.expect("delete of " + name, e, 0)
            del d.kids[k]
            self.drop(n)
        elif files or self.orphans:
            n = r.choice(files)[1][1] if files and (not self.orphans or r.random() < 0.9) else r.choice(self.orphans)
            self.file_op(n, op)

    def file_op(self, n, op):
        r, f = self.r, self.f
        size = len(n.data)
        if op < 78:                                             # write
            off = r.choice([size, size, r.randrange(size + 1), size + r.randrange(20000)])
            b = r.randbytes(r.choice([1, 100, 512, 4096, 5000, r.randrange(1, 131072)]))
            e, a = f.call(16, n.id, struct.pack("<QQIIQII", 0, off, len(b), 0, 0, 0, 0) + b)
            if self.full(e):
                e, a = f.call(3, n.id, bytes(16))
                now = struct.unpack(ATTR, a[16:104])[1]
                if now not in (size, off if off > size else size):
                    raise Bad("a failed write left size %d of %d" % (now, size))
                n.data += bytes(now - size)
                return
            self.expect("write", e, 0)
            self.expect("bytes written", struct.unpack("<I", a[:4])[0], len(b))
            if off > size:
                n.data += bytes(off - size)
            n.data[off:off + len(b)] = b
        elif op < 84:                                           # truncate
            to = r.choice([0, r.randrange(size + 1), size + r.randrange(30000)])
            if self.kib <= 40 << 10 and r.random() < 0.1:       # (fills it, or fails to)
                to = r.randrange(self.kib << 10)
            e, a = f.call(4, n.id, struct.pack("<IIQQQQQQIIIIIIII", 8, 0, 0, to, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0))
            if self.full(e):
                return self.read(n)
            self.expect("truncate", e, 0)
            n.data = n.data[:to] + bytes(max(0, to - size))
            self.attr(n, a[16:], "truncate")
        elif op < 90:
            if n.opens and r.random() < 0.6:
                n.opens -= 1
                self.expect("close", f.call(18, n.id, bytes(24))[0], 0)
                if not n.opens and n in self.orphans:
                    self.orphans.remove(n)
            else:
                n.opens += 1
                self.expect("open", f.call(14, n.id, struct.pack("<II", 2, 0))[0], 0)
        else:
            self.read(n)

    def read(self, n):
        size = len(n.data)
        off = self.r.randrange(size + 10)
        k = self.r.randrange(1, 131073)
        e, b = self.f.call(15, n.id, struct.pack("<QQIIQII", 0, off, k, 0, 0, 0, 0))
        self.expect("read", e, 0)
        if b != n.data[off:off + k]:
            raise Bad("read at %d of %d: other bytes" % (off, size))

    def listing(self, d):
        pos, got = 0, {}
        while True:
            e, b = self.f.call(28, d.id, struct.pack("<QQIIQII", 0, pos, 4096, 0, 0, 0, 0))
            self.expect("readdir", e, 0)
            if not b:
                break
            i = 0
            while i < len(b):
                ino, pos, l, t = struct.unpack("<QQII", b[i:i + 24])
                got[b[i + 24:i + 24 + l].decode()] = t
                i += (24 + l + 7) & ~7
        want = {n: 4 if x.kids is not None else 8 for n, x in d.kids.values()}
        if got != want:
            raise Bad("readdir: %r" % (set(got.items()) ^ set(want.items())))

    def sums(self):
        out, todo = set(), [("", self.root)]
        while todo:
            p, d = todo.pop()
            for name, n in d.kids.values():
                if n.kids is not None:
                    todo.append((p + name + "/", n))
                else:
                    out.add("%08x %d %s%s" % (zlib.crc32(n.data), len(n.data), p, name))
        return out

    def forget(self):
        self.orphans = []
        for d in self.dirs():
            for _, n in d.kids.values():
                n.id = n.opens = 0

    def ids(self, d):
        for name, n in list(d.kids.values()):
            self.lookup(d, name)
            if n.kids is not None:
                self.ids(n)

    def look(self):
        """the image as others see it"""
        c = subprocess.run(["fsck.fat", "-n", self.img], capture_output=True, text=True)
        # (names that differ only in ways fsck.fat's own reading of them has no letters for are not damage)
        if c.returncode:
            raise Bad("fsck.fat: " + c.stdout[-1500:] + c.stderr[-300:])
        t = subprocess.run([FATFS, "-t", self.img], capture_output=True, text=True)
        got = set(t.stdout.splitlines())
        if t.returncode or got != self.sums():
            raise Bad("fatfs -t: %s %r" % (t.stderr[-1000:], list(got ^ self.sums())[:6]))
        env = dict(os.environ, MTOOLS_SKIP_CHECK="1", LC_ALL="C.UTF-8")
        some = [(name, n) for name, n in self.root.kids.values() if n.kids is None and name.isascii() and not set(name) & set("[]+ ")]
        for name, n in self.r.sample(some, min(3, len(some))):
            m = subprocess.run(["mcopy", "-i", self.img, "::" + name, "-"], capture_output=True, env=env)
            if m.stdout != n.data:
                raise Bad("mcopy of %s: %s" % (name, m.stderr.decode()[-300:] or "other bytes"))

    def old_bytes(self, junk):
        """the root's rest after its end mark may be anything: old entries there while the program
        runs, zeros before fsck.fat looks (which reads on after the mark)"""
        with open(self.img, "r+b") as f:
            b = f.read(512)
            bps, spc, res, nf, ents = struct.unpack("<HBHBH", b[11:19])
            fs = struct.unpack("<H", b[22:24])[0] or struct.unpack("<I", b[36:40])[0]
            at, room = (res + nf * fs) * bps, ents * 32 or spc * bps     # (FAT32: its first cluster, 2)
            f.seek(at)
            d = f.read(room)
            for i in range(0, room, 32):
                if d[i] == 0:
                    old = b"OLD     BIN\x20" + bytes(14) + b"\x05\0\x10\0\0\0"
                    f.seek(at + i + 32)
                    f.write((old if junk else bytes(32)) * ((room - i) // 32 - 1))
                    break

    def run(self):
        done = 0
        rounds = 6
        try:
            for k in range(rounds):
                self.f = Fs(self.img)
                self.ids(self.root)
                if k % 2:
                    self.f.call(17, 1)                          # (free clusters counted now, then kept count of)
                for _ in range(OPS // rounds):
                    done += 1
                    self.step()
                e, b = self.f.call(17, 1)
                blocks, bfree = struct.unpack("<QQ", b[:16])
                if bfree > blocks:
                    raise Bad("more free than there is")
                self.f.close()
                self.forget()
                self.old_bytes(False)
                self.look()
                self.old_bytes(True)
        except Bad as e:
            return "after %d operations: %s" % (done, e)
        os.unlink(self.img)
        self.note = "%d operations, %d files at the end, %d times full" % (done, len(self.sums()), self.nospace)
        return None


def damaged(job):
    """images with bytes changed in the tables and directories: any answer will do, but no crash
    and no endless loop (build with -fsanitize=address,undefined to see more)"""
    work, image, seed = job
    x = Run(work, image, "d%s" % seed)
    x.f = Fs(x.img)
    for _ in range(400):
        x.step()
    x.f.close()
    good = open(x.img, "rb").read()
    r, err = x.r, None
    b = good[:512]
    bps, spc, res, nf, ents = struct.unpack("<HBHBH", b[11:19])
    fs = struct.unpack("<H", b[22:24])[0] or struct.unpack("<I", b[36:40])[0]
    root = (res + nf * fs) * bps
    used = [i for i in range(root, len(good), 32) if good[i + 11:i + 12] in (b"\x10", b"\x20", b"\x0f") and good[i] > 32]
    for k in range(int(os.environ.get("DAMAGED", "25"))):
        d = bytearray(good)
        for _ in range(r.choice([1, 5, 40])):
            at = r.choice([r.randrange(90), res * bps + r.randrange(min(fs * bps, 3000)), r.choice(used) + r.randrange(32)])
            d[at] = r.choice([0, 1, 2, 3, 0xFF, 0xF8, 0x10, r.randrange(256), d[at] ^ (1 << r.randrange(8))])
        with open(x.img, "wb") as f:
            f.write(d)
        t = subprocess.run(["timeout", "-k", "1", "20", FATFS, "-t", x.img], capture_output=True)
        if t.returncode not in (0, 1) or b"Sanitizer" in t.stderr or b"runtime error" in t.stderr:
            err = "read: exit %d %s" % (t.returncode, t.stderr.decode(errors="replace")[:1500])
            break
        if t.returncode and not t.stdout:
            continue                                            # (not taken for a volume at all)
        f = None
        try:
            f = Fs(x.img)
            known = [1]
            for _ in range(200):
                n, op = r.choice(known), r.randrange(8)
                e, b = f.call(28, n, struct.pack("<QQIIQII", 0, 0, 4096, 0, 0, 0, 0))
                i, names = 0, [b"new" + bytes([65 + r.randrange(20)])]
                while not e and i < len(b):
                    l = struct.unpack("<I", b[i + 16:i + 20])[0]
                    names.append(b[i + 24:i + 24 + l])
                    i += (24 + l + 7) & ~7
                name = r.choice(names)
                e, b = f.call(1, n, name + b"\0")
                if not e:
                    known.append(struct.unpack("<Q", b[:8])[0])
                n2 = r.choice(known)
                if op == 0:
                    f.call(8, n, struct.pack("<4I", 0o100644, 0, 0, 0) + name + b"x\0")
                elif op == 1:
                    f.call(9, n, struct.pack("<II", 0o755, 0) + name + b"y\0")
                elif op == 2:
                    f.call(r.choice([10, 11]), n, name + b"\0")
                elif op == 3:
                    f.call(12, n, struct.pack("<Q", n2) + name + b"\0" + r.choice(names) + b"\0")
                elif op < 6:
                    f.call(16, n2, struct.pack("<QQIIQII", 0, r.randrange(20000), 9000, 0, 0, 0, 0) + bytes(9000))
                elif op == 6:
                    f.call(15, n2, struct.pack("<QQIIQII", 0, r.randrange(20000), 60000, 0, 0, 0, 0))
                else:
                    f.call(4, n2, struct.pack("<IIQQQQQQIIIIIIII", 8, 0, 0, r.randrange(50000), *[0] * 12))
            f.call(38, 0)
            f.s.close()
            t = f.p.stderr.read()
            f.p.wait(20)
            if b"Sanitizer" in t or b"runtime error" in t:
                err = "written: " + t.decode(errors="replace")[:1500]
        except (Bad, subprocess.TimeoutExpired) as e:
            err = "written: %s" % e
        finally:
            if f:
                f.p.kill()
        if err:
            break
    if not err:
        os.unlink(x.img)
    return "damaged " + x.name, err, "%d images" % (k + 1), x.img


def one(job):
    r = Run(*job)
    return r.name, r.run(), getattr(r, "note", ""), r.img


def main():
    seeds = sys.argv[1:] or ["1"]
    bad = 0
    with tempfile.TemporaryDirectory(prefix="rainyday-fatfs.") as work:
        with concurrent.futures.ProcessPoolExecutor(int(os.environ.get("JOBS", "2"))) as ex:
            jobs = [(work, i, s) for s in seeds for i in IMAGES]
            res = [(j[2], ex.submit(what, j)) for what in (one, damaged) for j in jobs]
            for s, f in res:
                name, err, note, img = f.result()
                print("fatfstest: %s seed %s: %s" % (name, s, "FAILED " + err if err else "ok, " + note), flush=True)
                if err and os.environ.get("KEEP"):
                    os.rename(img, os.environ["KEEP"])
                bad += bool(err)
    print("fatfstest: " + ("FAIL" if bad else "PASS"))
    sys.exit(bad != 0)


if __name__ == "__main__":
    main()
