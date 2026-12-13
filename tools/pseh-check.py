#!/usr/bin/env python3
# ReactOS's PSEH2 as gcc builds it for amd64 (sdk/lib/pseh/include/pseh/pseh2_64.h; tickets 0138, 0139), checked in
# built DLLs or objects that keep their local symbols (ros-build's do):
#  - entry: a filter's or finally's entry (__seh2$$filter__N), which __C_specific_handler calls with its own rbp,
#    must run nothing before its jump to __seh2_global_filter_func but `mov %rbp,%rax` and a lea (0138: gcc put
#    stores through the caller's rbp there).
#  - range: a try's scope, [__seh2$$begin_try__N, __seh2$$end_try__N), must be more than a byte (0138: begin
#    after end, or both on one place, and the handler never matches).
#  - body (with OBJ:SRC, the object built with -g): every instruction from a line inside the try's body must lie
#    in its scope (0139). Lines of other files (inlined code) are not counted.
#   tools/pseh-check.py FILE... [OBJ:SRC...]  [-v]     exit 1 if any entry or range is bad
import collections, re, subprocess, sys

def objdump(*a):
    return subprocess.run(['x86_64-w64-mingw32-objdump', *a], capture_output=True, text=True).stdout

def entries(f):
    bad, tot, cur, ins = [], 0, None, []
    for l in objdump('-d', '--no-show-raw-insn', f).splitlines():
        m = re.match(r'^[0-9a-f]+ <(.*)>:', l)
        if m:
            cur, ins = (m.group(1) if '$$filter' in m.group(1) else None), []
            continue
        if cur and '\t' in l:
            i = l.split('\t', 1)[1].strip()
            if i.startswith('jmp'):
                if 'global_filter' in i:
                    tot += 1
                    extra = [x for x in ins if not (x.startswith('mov    %rbp,%rax') or x.startswith('lea '))]
                    if extra:
                        bad.append(f'{cur}: {"; ".join(extra)}')
                cur = None
            else:
                ins.append(i)
    return tot, bad

def scopes(f):
    b, e = collections.defaultdict(list), collections.defaultdict(list)
    for l in objdump('-t', f).splitlines():
        m = re.search(r' 0x([0-9a-f]+) __seh2\$\$(begin|end)_try__(\d+)$', l)
        if m:
            (b if m.group(2) == 'begin' else e)[int(m.group(3))].append(int(m.group(1), 16))
    return b, e

def ranges(f):
    b, e = scopes(f)
    bad = [n for n in b if len(b[n]) == 1 and len(e.get(n, [])) == 1 and e[n][0] - b[n][0] <= 1]
    return sum(len(v) for v in b.values()), sorted(bad)

def body(obj, src, verbose):
    lines = open(src, errors='replace').read().split('\n')
    b, e = scopes(obj)
    tries = {}
    for n in b:
        if len(b[n]) != 1 or len(e.get(n, [])) != 1:
            continue
        depth = 0
        for i in range(n - 2, -1, -1):  # (its _SEH2_TRY: the nearest one before line n not closed before it)
            if '_SEH2_END' in lines[i]:
                depth += 1
            if '_SEH2_TRY' in lines[i]:
                if depth == 0:
                    tries[n] = (i + 1, b[n][0], e[n][0])
                    break
                depth -= 1
    base, cur = src.split('/')[-1], None
    out, tot = collections.Counter(), collections.Counter()
    for l in objdump('-dl', '--no-show-raw-insn', obj).splitlines():
        m = re.match(r'^(\S.*):(\d+)( \(discriminator \d+\))?$', l)
        if m:
            cur = int(m.group(2)) if m.group(1).endswith(base) else None
            continue
        m = re.match(r'^\s+([0-9a-f]+):\t(.*)', l)
        if m and cur:
            a = int(m.group(1), 16)
            for n, (t, lo, hi) in tries.items():
                if t < cur < n:
                    tot[n] += 1
                    if not lo <= a < hi:
                        out[n] += 1
                        if verbose:
                            print(f'  try {n}: line {cur}: {m.group(2).strip()}')
    return len(tries), {n: (out[n], tot[n]) for n in out}

def main():
    verbose = '-v' in sys.argv
    ok = True
    for a in (x for x in sys.argv[1:] if x != '-v'):
        if ':' in a:
            obj, src = a.split(':', 1)
            n, outs = body(obj, src, verbose)
            print(f'{obj.split("/")[-1]}: body: {n} tries, {len(outs)} with code outside their scope' +
                  ''.join(f' {k}:{o}/{t}' for k, (o, t) in sorted(outs.items())))
            continue
        nt, be = entries(a)
        nr, br = ranges(a)
        print(f'{a.split("/")[-1]}: entries {nt}, bad {len(be)}; tries {nr}, empty scopes {len(br)}' +
              (' (' + ' '.join(map(str, br)) + ')' if br else ''))
        for x in be if verbose else []:
            print('  ' + x)
        ok &= not be and not br
    sys.exit(0 if ok else 1)

main()
