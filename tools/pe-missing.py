#!/usr/bin/env python3
"""What a Windows program imports that NOT's DLLs do not export (ticket 0106).

  tools/pe-missing.py PROGRAM_OR_DLL... -- DIR...

For each PE before '--': its imports (by name and by ordinal), each looked
up in the DLL of that name in the DIRs (the first DIR that has it wins:
give the patched ones first, then the program's own directory, then
ReactOS's system32). Prints the missing ones, and DLLs not found at all.
Forwarders are not followed (a forwarded export counts as there).
Delay-loaded imports are listed too (marked "delay"): they fail late."""
import os
import struct
import sys


class PE:
    def __init__(self, path):
        self.d = open(path, 'rb').read()
        d = self.d
        pe = struct.unpack_from('<I', d, 0x3c)[0]
        if d[pe:pe + 4] != b'PE\0\0':
            raise ValueError('not PE')
        n = struct.unpack_from('<H', d, pe + 6)[0]
        opt = pe + 24
        magic = struct.unpack_from('<H', d, opt)[0]
        self.p64 = magic == 0x20b
        dd = opt + (112 if self.p64 else 96)
        self.dirs = [struct.unpack_from('<II', d, dd + 8 * i) for i in range(16)]
        so = opt + struct.unpack_from('<H', d, pe + 20)[0]
        self.secs = [struct.unpack_from('<IIII', d, so + 40 * i + 8) for i in range(n)]

    def off(self, rva):
        for vs, va, rs, ro in self.secs:
            if va <= rva < va + max(vs, rs):
                return rva - va + ro
        return None

    def cstr(self, rva):
        o = self.off(rva)
        return self.d[o:self.d.index(b'\0', o)].decode('latin-1')

    def exports(self):
        rva, size = self.dirs[0]
        names, ords = set(), set()
        if not rva:
            return names, ords
        e = self.off(rva)
        base, nf, nn, af, np_, no = struct.unpack_from('<IIIIII', self.d, e + 16)
        for i in range(nf):
            if struct.unpack_from('<I', self.d, self.off(af) + 4 * i)[0]:
                ords.add(base + i)
        for i in range(nn):
            names.add(self.cstr(struct.unpack_from('<I', self.d, self.off(np_) + 4 * i)[0]))
        return names, ords

    def _thunks(self, rva):
        size = 8 if self.p64 else 4
        flag = 1 << (63 if self.p64 else 31)
        o = self.off(rva)
        while o is not None:            # (an old-style delay table, by address not RVA: not read)
            v = struct.unpack_from('<Q' if self.p64 else '<I', self.d, o)[0]
            if not v:
                return
            if v & flag:
                yield ('#', v & 0xFFFF)
            else:
                yield ('n', self.cstr((v & 0x7FFFFFFF) + 2))
            o += size

    def imports(self):
        out = []
        rva, _ = self.dirs[1]
        o = self.off(rva) if rva else None
        while o is not None:
            olt, _, _, name, iat = struct.unpack_from('<IIIII', self.d, o)
            if not name:
                break
            out += [(self.cstr(name), t, '') for t in self._thunks(olt or iat)]
            o += 20
        rva, _ = self.dirs[13]                  # (delay-load)
        o = self.off(rva) if rva else None
        while o is not None:
            attr, name, _, _, iat, intt = struct.unpack_from('<IIIIII', self.d, o)
            if not name:
                break
            out += [(self.cstr(name), t, 'delay') for t in self._thunks(intt)]
            o += 32
        return out


def find(dll, dirs):
    for d in dirs:
        try:
            for f in os.listdir(d):
                if f.lower() == dll.lower():
                    return os.path.join(d, f)
        except OSError:
            pass
    return None


def main():
    a = sys.argv[1:]
    if '--' not in a:
        sys.exit(__doc__)
    i = a.index('--')
    progs, dirs = a[:i], a[i + 1:]
    cache, bad = {}, 0
    for p in progs:
        missing = []
        for dll, (kind, what), how in PE(p).imports():
            if dll.lower() not in cache:
                f = find(dll, dirs + [os.path.dirname(p)])
                cache[dll.lower()] = PE(f).exports() if f else None
            ex = cache[dll.lower()]
            tag = f' ({how})' if how else ''
            if ex is None:
                missing.append(f'{dll}: no such DLL{tag}')
            elif (kind == 'n' and what not in ex[0]) or (kind == '#' and what not in ex[1]):
                missing.append(f'{dll}!{what if kind == "n" else "#%d" % what}{tag}')
        for m in sorted(set(missing)):
            print(f'{os.path.basename(p)}: {m}')
        bad += len(set(missing))
    sys.exit(1 if bad else 0)


main()
