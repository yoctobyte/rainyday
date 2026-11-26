#!/usr/bin/env python3
"""tools/fuzzdiff.py LINUX.console RAINYDAY.console [--all]: the fuzzer's
results (DIFF=1 OUT=... tools/fuzz.sh) on Linux and on Rainyday compared,
generation by generation, up to the first call whose result differs (past
it, the two processes' states differ too). The first differences, counted
by system call and the two results: what Rainyday does not do as Linux
does. --all: each one, with its generation and call.

Results are compared as classes: success, or the errno. Whether one class
or the other is right is for a reader to say: it is a list of where to look
(ticket 0055)."""
import errno
import os
import sys
from collections import Counter

NAMES = {}
try:                                    # the x86-64 numbers' names, from the kernel's header
    import re
    for line in open(os.path.dirname(os.path.dirname(os.path.abspath(__file__))) + "/kernel/arch/x86_64/include/asm/unistd.h"):
        m = re.match(r"#define __NR_(\w+)\s+(\d+)", line)
        if m:
            NAMES[int(m.group(2))] = m.group(1)
except OSError:
    pass


def load(path):
    gens = {}
    for line in open(path, errors="replace"):
        if line.startswith("fz-res "):
            head, _, rest = line.partition(":")
            g = int(head.split()[1])
            gens[g] = [tuple(int(x) for x in t.split(".")) for t in rest.split() if "." in t]
    return gens


def res(e):
    return "ok" if e == 0 else errno.errorcode.get(e, str(e))


def main():
    a, b = load(sys.argv[1]), load(sys.argv[2])
    every = "--all" in sys.argv
    same, firsts, ended = 0, Counter(), 0
    lens = []
    for g in sorted(set(a) & set(b)):
        x, y = a[g], b[g]
        k = 0
        while k < len(x) and k < len(y) and x[k] == y[k]:
            k += 1
        lens.append(k)
        if k == len(x) and k == len(y):
            same += 1
            continue
        if k == len(x) or k == len(y):  # one ended there (a signal, its limit)
            ended += 1
            continue
        nr = x[k][0]
        key = (nr, res(x[k][1]), res(y[k][1]))
        firsts[key] += 1
        if every:
            print(f"  generation {g} call {k}: {NAMES.get(nr, nr)}: Linux {key[1]}, Rainyday {key[2]}")
    n = len(lens)
    print(f"fuzzdiff: {n} generations in both; {same} alike to the end, {ended} where one ended first, "
          f"{sum(firsts.values())} with a different result; alike for {sum(lens) / max(n, 1):.0f} calls on average")
    for (nr, x, y), c in firsts.most_common(40):
        print(f"  {c:5}  {NAMES.get(nr, nr):24} Linux {x:12} Rainyday {y}")


main()
