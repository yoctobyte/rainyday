#!/usr/bin/env python3
# A call stack from NOT's stack dump: NOT_DEBUG's verbose log (APPS_TRACE=1) keeps, at a program's first exceptions,
# "stackdump RIP RSP regs RAX..R15", its modules ("module NAME BASE SIZE") and its stack's bytes. This walks them back
# frame by frame by the modules' own x64 unwind data (.pdata, UNWIND_INFO), as NT's RtlVirtualUnwind does.
#   unwind.py NOT.LOG [N] -- DIR...   (N: which dump, 1 the first; DIRs: where the modules' files are)
import os, struct, sys

def u16(d, o): return struct.unpack_from('<H', d, o)[0]
def u32(d, o): return struct.unpack_from('<I', d, o)[0]

class PE:
    def __init__(self, path):
        d = self.d = open(path, 'rb').read()
        pe = u32(d, 0x3C)
        nsec, opt = u16(d, pe + 6), u16(d, pe + 20)
        oh = pe + 24
        self.secs = [(u32(d, s + 12), max(u32(d, s + 8), u32(d, s + 16)), u32(d, s + 20))
                     for s in (oh + opt + 40 * i for i in range(nsec))]
        rva, size = u32(d, oh + 112 + 3 * 8), u32(d, oh + 112 + 3 * 8 + 4)   # (the exception directory)
        o = self.off(rva)
        self.funcs = [struct.unpack_from('<III', d, o + 12 * i) for i in range(size // 12)] if o is not None else []
        self.syms = None

    def off(self, rva):
        for va, sz, raw in self.secs:
            if va <= rva < va + sz:
                return raw + rva - va
        return None

    def func(self, rva):
        lo, hi = 0, len(self.funcs)
        while lo < hi:
            m = (lo + hi) // 2
            b, e, _ = self.funcs[m]
            if rva < b: hi = m
            elif rva >= e: lo = m + 1
            else: return self.funcs[m]
        return None

def unwind(pe, rva, regs, mem):
    """one frame back: regs (16, rsp index 4) changed in place; the return address, or None"""
    f = pe.func(rva)
    if f is None:                                   # (a leaf: its return address on top)
        ret = mem(regs[4]); regs[4] += 8
        return ret
    begin, _, info = f
    in_func = rva - begin
    while True:
        o = pe.off(info & ~1)
        d = pe.d
        ver, prolog, n, fr = d[o] & 7, d[o + 1], d[o + 2], d[o + 3]
        freg, foff = fr & 15, fr >> 4
        flags = d[o] >> 3
        i = 0
        while i < n:
            at, op, inf = d[o + 4 + 2 * i], d[o + 5 + 2 * i] & 15, d[o + 5 + 2 * i] >> 4
            slot = lambda k: u16(d, o + 4 + 2 * (i + k))
            done = at <= in_func                    # (a prolog's step not yet made: skipped)
            if op == 0:                             # UWOP_PUSH_NONVOL
                if done: regs[inf] = mem(regs[4]); regs[4] += 8
                i += 1
            elif op == 1:                           # UWOP_ALLOC_LARGE
                if inf == 0: sz, k = slot(1) * 8, 2
                else: sz, k = slot(1) | slot(2) << 16, 3
                if done: regs[4] += sz
                i += k
            elif op == 2:                           # UWOP_ALLOC_SMALL
                if done: regs[4] += inf * 8 + 8
                i += 1
            elif op == 3:                           # UWOP_SET_FPREG
                if done: regs[4] = regs[freg] - foff * 16
                i += 1
            elif op == 4:                           # UWOP_SAVE_NONVOL
                if done: regs[inf] = mem(regs[4] + slot(1) * 8)
                i += 2
            elif op == 5:                           # UWOP_SAVE_NONVOL_FAR
                if done: regs[inf] = mem(regs[4] + (slot(1) | slot(2) << 16))
                i += 3
            elif op == 6:                           # UWOP_EPILOG (version 2): 2 slots
                i += 2
            elif op == 8: i += 2                    # UWOP_SAVE_XMM128
            elif op == 9: i += 3                    # UWOP_SAVE_XMM128_FAR
            elif op == 10:                          # UWOP_PUSH_MACHFRAME
                if inf: regs[4] += 8
                ret = mem(regs[4]); regs[4] = mem(regs[4] + 24)
                return ret
            else:
                i += 1
        if not flags & 4:                           # (UNW_FLAG_CHAININFO: the parent's codes too)
            break
        c = o + 4 + 2 * (n + (n & 1))
        begin, _, info = struct.unpack_from('<III', d, c)
        in_func = 1 << 30                           # (the parent's prolog: all done)
    ret = mem(regs[4]); regs[4] += 8
    return ret

def main():
    a = sys.argv[1:]
    dirs = a[a.index('--') + 1:] if '--' in a else []
    a = a[:a.index('--')] if '--' in a else a
    log, want = a[0], int(a[1]) if len(a) > 1 else 1
    dumps, cur = [], None
    for line in open(log, 'r', errors='replace'):
        t = line.split()
        if len(t) >= 21 and t[0] == 'not:' and t[1] == 'stackdump' and t[4] == 'regs':
            cur = {'rip': int(t[2], 16), 'rsp': int(t[3], 16), 'regs': [int(x, 16) for x in t[5:21]],
                   'mods': [], 'mem': {}}
            dumps.append(cur)
        elif cur and len(t) == 5 and t[1] == 'module':
            cur['mods'].append((t[2], int(t[3], 16), int(t[4], 16)))
        elif cur and len(t) == 18 and t[1].startswith('stackdump+'):
            o = int(t[1][10:], 16)
            for k, v in enumerate(t[2:]):
                cur['mem'][cur['rsp'] + o + 8 * k] = int(v, 16)
    if len(dumps) < want:
        sys.exit('unwind.py: no stack dump %d in %s' % (want, log))
    dp = dumps[want - 1]
    files, pes = {}, {}
    for dr in dirs:
        for root, _, fs in os.walk(dr):
            for f in fs:
                files.setdefault(f.lower(), os.path.join(root, f))
    def mod(a):
        for name, base, size in dp['mods']:
            if base <= a < base + size:
                if name not in pes:
                    p = files.get(name.lower())
                    pes[name] = PE(p) if p else None
                return name, base, pes[name]
        return None, 0, None
    def mem(a):
        if a not in dp['mem']:
            raise KeyError('the stack at %#x is not in the dump' % a)
        return dp['mem'][a]
    regs, rip = list(dp['regs']), dp['rip']
    regs[4] = dp['rsp']
    for depth in range(64):
        name, base, pe = mod(rip)
        print('#%-2d %#x %-28s rsp %#x' % (depth, rip, '%s+%#x' % (name, rip - base) if name else '?', regs[4]))
        if not pe:
            print('    (no file for it: the walk ends)' if name else '    (in no module: the walk ends)')
            break
        try:
            rip = unwind(pe, rip - base, regs, mem)
        except KeyError as e:
            print('    (%s)' % e.args[0])
            break
        if not rip:
            break

main()
