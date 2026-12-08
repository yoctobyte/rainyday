#!/usr/bin/env python3
"""The DLLs a PE file delay-loads (its delay import directory), one per line.

    tools/pe-delay-imports.py FILE.dll ...

(objdump -p lists a PE's imports, not its delay-loaded ones; rulswtest's APP
closure needs both: comctl32 v6 delay-loads uxtheme, say.)
"""
import struct
import sys


def delay_imports(path):
    with open(path, 'rb') as f:
        b = f.read()
    if b[:2] != b'MZ':
        return []
    pe = struct.unpack_from('<I', b, 0x3C)[0]
    if b[pe:pe + 4] != b'PE\0\0':
        return []
    nsec, = struct.unpack_from('<H', b, pe + 6)
    optsize, = struct.unpack_from('<H', b, pe + 20)
    opt = pe + 24
    magic, = struct.unpack_from('<H', b, opt)
    dirs = opt + (112 if magic == 0x20B else 96)
    rva, size = struct.unpack_from('<II', b, dirs + 13 * 8)    # IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT
    if not rva:
        return []
    secs = []
    for i in range(nsec):
        s = opt + optsize + 40 * i
        vsize, vaddr, rawsize, rawptr = struct.unpack_from('<IIII', b, s + 8)
        secs.append((vaddr, max(vsize, rawsize), rawptr))

    def off(r):
        for vaddr, n, rawptr in secs:
            if vaddr <= r < vaddr + n:
                return r - vaddr + rawptr
        raise ValueError(hex(r))

    names = []
    at = off(rva)
    while at + 32 <= len(b):
        attrs, name_rva = struct.unpack_from('<II', b, at)
        if not name_rva:
            break
        n = off(name_rva)
        names.append(b[n:b.index(b'\0', n)].decode('ascii', 'replace'))
        at += 32
    return names


for p in sys.argv[1:]:
    try:
        for n in delay_imports(p):
            print(n)
    except (OSError, ValueError, struct.error) as e:
        print(f'pe-delay-imports: {p}: {e}', file=sys.stderr)
