#!/usr/bin/env python3
"""A PE file's exports and imports, and an import renamed in place (ticket 0100).
  pe-tool.py exports FILE               its exported names, one a line
  pe-tool.py imports FILE DLL           the names it imports from DLL
  pe-tool.py rename-import FILE OLD NEW  OLD's import descriptor names NEW (no longer than OLD), in place"""
import struct, sys

def pe(data):
    o = struct.unpack_from('<I', data, 0x3C)[0]
    assert data[o:o + 4] == b'PE\0\0', 'not a PE file'
    nsec, osz = struct.unpack_from('<H', data, o + 6)[0], struct.unpack_from('<H', data, o + 20)[0]
    opt = o + 24
    magic = struct.unpack_from('<H', data, opt)[0]
    dd = opt + (112 if magic == 0x20B else 96)
    secs = []
    for i in range(nsec):
        s = opt + osz + 40 * i
        vsz, va, rsz, rp = struct.unpack_from('<IIII', data, s + 8)
        secs.append((va, max(vsz, rsz), rp))
    def off(rva):
        for va, sz, rp in secs:
            if va <= rva < va + sz:
                return rva - va + rp
        raise ValueError('rva %#x outside the sections' % rva)
    def dirent(i):
        return struct.unpack_from('<II', data, dd + 8 * i)
    return off, dirent, magic == 0x20B

def cstr(data, o):
    return data[o:data.index(b'\0', o)].decode('latin-1')

def exports(data):
    off, dirent, _ = pe(data)
    rva, sz = dirent(0)
    if not rva:
        return []
    e = off(rva)
    n, names = struct.unpack_from('<I', data, e + 24)[0], struct.unpack_from('<I', data, e + 32)[0]
    return [cstr(data, off(struct.unpack_from('<I', data, off(names) + 4 * i)[0])) for i in range(n)]

def descriptors(data):
    off, dirent, wide = pe(data)
    rva, _ = dirent(1)
    d = off(rva)
    while True:
        oft, _, _, name, ft = struct.unpack_from('<IIIII', data, d)
        if not name:
            return
        yield d, off(name), oft or ft, wide
        d += 20

def imports(data, dll):
    off, _, _ = pe(data)
    out = []
    for d, no, thunks, wide in descriptors(data):
        if cstr(data, no).lower() != dll.lower():
            continue
        t, step = off(thunks), 8 if wide else 4
        while True:
            v = struct.unpack_from('<Q' if wide else '<I', data, t)[0]
            if not v:
                break
            if not v >> (63 if wide else 31):
                out.append(cstr(data, off(v & 0x7FFFFFFF) + 2))
            t += step
    return out

def main():
    cmd, f = sys.argv[1], sys.argv[2]
    data = bytearray(open(f, 'rb').read())
    if cmd == 'exports':
        print('\n'.join(exports(data)))
    elif cmd == 'imports':
        print('\n'.join(imports(data, sys.argv[3])))
    elif cmd == 'rename-import':
        old, new = sys.argv[3], sys.argv[4].encode()
        n = 0
        for d, no, _, _ in descriptors(data):
            if cstr(data, no).lower() == old.lower():
                assert len(new) <= len(old), 'the new name is longer'
                data[no:no + len(old)] = new + b'\0' * (len(old) - len(new))
                n += 1
        if not n:
            sys.exit('%s: no import of %s' % (f, old))
        open(f, 'wb').write(data)
    else:
        sys.exit(__doc__)

main()
