#!/usr/bin/env python3
"""Write a newc cpio archive (the initramfs format) without a staging tree.

    mkcpio.py [--page-align | --page-align-big] OUT.cpio SPEC...

Each SPEC is one of
    DEST=SRC        a regular file (mode from SRC) at DEST
    DEST=SRC/       the tree under directory SRC, at DEST (files, dirs, symlinks)
    DEST/           an empty directory
DEST paths are relative to the root ("init", "pxx/compiler/pascal26").
Parent directories are added as needed. Owner is root, mtime from the source.

--page-align: each regular file's data starts at a multiple of 4096 from
the archive's start (its name is padded with NULs, which the name size
counts): a kernel that keeps the archive where it is can use the pages of
the archive as the files' (Rainyday on the ESP32-S3: the initramfs in flash).
A 32-bit Xtensa program linked at fixed addresses (ET_EXEC) starts at a
multiple of 65536: Rainyday maps its code there, in 64 KiB pages.

--page-align-big: the same for files of 64 KiB or more only (the PC's
initramfs: Rainyday keeps such a file's pages where the loader put them
instead of copying them, ticket 0065; small ones are copied anyway, and
padding them would only grow the archive).
"""
import os
import stat
import sys


def fixed_xtensa(data):
    """an ELF32 Xtensa executable at fixed addresses (ET_EXEC, EM_XTENSA)"""
    return (data[:5] == b"\x7fELF\x01" and len(data) > 20 and
            int.from_bytes(data[16:18], "little") == 2 and int.from_bytes(data[18:20], "little") == 94)


class Archive:
    def __init__(self, out, page_align=False):
        self.out = out
        self.ino = 1
        self.dirs = set()
        self.page_align = page_align
        self.pos = 0

    def entry(self, name, mode, data=b"", mtime=0):
        nameb = name.encode() + b"\0"
        if self.page_align and stat.S_ISREG(mode) and data and \
                (self.page_align != "big" or len(data) >= 65536):
            align = 65536 if fixed_xtensa(data) else 4096
            nameb += b"\0" * (-(self.pos + 110 + len(nameb)) % align)
        hdr = "070701" + "".join("%08X" % v for v in (
            self.ino, mode, 0, 0, 2 if stat.S_ISDIR(mode) else 1, int(mtime),
            len(data), 0, 0, 0, 0, len(nameb), 0))
        self.ino += 1
        pad1 = b"\0" * (-(110 + len(nameb)) % 4)
        pad2 = b"\0" * (-len(data) % 4)
        self.out.write(hdr.encode() + nameb + pad1 + data + pad2)
        self.pos += 110 + len(nameb) + len(pad1) + len(data) + len(pad2)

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
    args = sys.argv[1:]
    page_align = False
    if args and args[0] in ("--page-align", "--page-align-big"):
        page_align = "big" if args[0] == "--page-align-big" else True
        args = args[1:]
    if len(args) < 2:
        sys.exit(__doc__)
    with open(args[0], "wb") as out:
        a = Archive(out, page_align)
        for spec in args[1:]:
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
