#!/usr/bin/env python3
"""Write a newc cpio archive (the initramfs format) without a staging tree.

    mkcpio.py OUT.cpio SPEC...

Each SPEC is one of
    DEST=SRC        a regular file (mode from SRC) at DEST
    DEST=SRC/       the tree under directory SRC, at DEST (files, dirs, symlinks)
    DEST/           an empty directory
DEST paths are relative to the root ("init", "pxx/compiler/pascal26").
Parent directories are added as needed. Owner is root, mtime from the source.
"""
import os
import stat
import sys


class Archive:
    def __init__(self, out):
        self.out = out
        self.ino = 1
        self.dirs = set()

    def entry(self, name, mode, data=b"", mtime=0):
        nameb = name.encode() + b"\0"
        hdr = "070701" + "".join("%08X" % v for v in (
            self.ino, mode, 0, 0, 2 if stat.S_ISDIR(mode) else 1, int(mtime),
            len(data), 0, 0, 0, 0, len(nameb), 0))
        self.ino += 1
        self.out.write(hdr.encode() + nameb)
        self.out.write(b"\0" * (-(110 + len(nameb)) % 4))
        self.out.write(data)
        self.out.write(b"\0" * (-len(data) % 4))

    def mkdirs(self, path):
        parts = path.split("/")
        for i in range(1, len(parts) + 1):
            d = "/".join(parts[:i])
            if d and d not in self.dirs:
                self.dirs.add(d)
                self.entry(d, stat.S_IFDIR | 0o755)

    def add(self, dest, src):
        st = os.lstat(src)
        self.mkdirs(os.path.dirname(dest))
        if stat.S_ISLNK(st.st_mode):
            self.entry(dest, stat.S_IFLNK | 0o777, os.readlink(src).encode(), st.st_mtime)
        elif stat.S_ISDIR(st.st_mode):
            self.mkdirs(dest)
            for n in sorted(os.listdir(src)):
                self.add(dest + "/" + n, os.path.join(src, n))
        elif stat.S_ISREG(st.st_mode):
            with open(src, "rb") as f:
                self.entry(dest, stat.S_IFREG | (st.st_mode & 0o7777), f.read(), st.st_mtime)

    def close(self):
        self.entry("TRAILER!!!", 0)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    with open(sys.argv[1], "wb") as out:
        a = Archive(out)
        for spec in sys.argv[2:]:
            if "=" in spec:
                dest, src = spec.split("=", 1)
                dest = dest.strip("/")
                src = src.rstrip("/") if src != "/" else src
                if dest == "" and os.path.isdir(src):     # "=DIR/": the tree at the root
                    for n in sorted(os.listdir(src)):
                        a.add(n, os.path.join(src, n))
                else:
                    a.add(dest, src)
            else:
                a.mkdirs(spec.strip("/"))
        a.close()


if __name__ == "__main__":
    main()
