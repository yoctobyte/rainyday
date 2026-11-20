#!/usr/bin/env python3
"""Rebuild rump archives from pxx objects, the way NetBSD's build makes them.

usage: mkarch.py CC_LOG GCC_OBJDIR PXX_PASSDIR WORKDIR ARCHIVE...
ARCHIVE is obj-relative (lib/librump/librump.a). For every member of gcc's
archive, the pxx object of the same source (pxxcc.py names it
md5(src)[:8]_base.o) is copied, its globals renamed to rumpns_* exactly as
NetBSD's rule does (nm -go | awk '$NF!~/^(rump|RUMP|__|_GLOBAL_OFFSET_TABLE|\\.TOC\\.)/'),
and archived in the same member order. Prints members it could not supply.

From frank-user's ~/rump-pxx-work/mkarch2.py (2026-11-18, ticket 0050),
taken as it was; tools/rump-pxx-build.sh runs it.
"""
import os, sys, shlex, hashlib, subprocess, shutil, re

log, gobj, passdir, work = sys.argv[1:5]
archives = sys.argv[5:]

# (cwd, output name) -> src, from the compile log
outmap = {}
for line in open(log):
    line = line.strip()
    if not line.startswith("cd "):
        continue
    cdpart, _, cmd = line.partition(" && ")
    cwd = shlex.split(cdpart)[1]
    argv = shlex.split(cmd)
    if "-c" not in argv or "-E" in argv or "-M" in argv or "-MM" in argv:
        continue
    src, out = None, None
    for i, x in enumerate(argv):
        if x == "-o" and i + 1 < len(argv):
            out = argv[i + 1]
        elif not x.startswith("-") and (x.endswith(".c") or x.endswith(".S")):
            src = os.path.normpath(os.path.join(cwd, x))
    if src is None:
        continue
    if out is None:
        out = os.path.basename(src)[:-2] + ".o"
    outmap[(os.path.normpath(cwd), out)] = (os.path.normpath(cwd), src)

ok = {}
for line in open(os.path.join(passdir, "results.tsv")):
    f = line.rstrip("\n").split("\t")
    if len(f) >= 5 and f[1] == "0":
        ok[(f[4], f[0])] = f[3]

skip = re.compile(r"^(rump|RUMP|__|_GLOBAL_OFFSET_TABLE|\.TOC\.)")
total_missing = 0
for a in archives:
    adir = os.path.normpath(os.path.join(gobj, os.path.dirname(a)))
    members = subprocess.run(["ar", "t", os.path.join(gobj, a)], capture_output=True,
                             text=True, check=True).stdout.split()
    wdir = os.path.join(work, os.path.dirname(a))
    os.makedirs(wdir, exist_ok=True)
    have, missing = [], []
    for m in members:
        key = outmap.get((adir, m))
        if key is None or key not in ok or not os.path.exists(ok[key]):
            missing.append((m, key))
            continue
        dst = os.path.join(wdir, m)
        shutil.copyfile(ok[key], dst)
        # rename exactly what gcc's own member renamed: a rumpcomp_user
        # (host-side) object keeps its libc names
        gmem = subprocess.run(["ar", "p", os.path.join(gobj, a), m], capture_output=True).stdout
        gtmp = dst + ".gcc"
        open(gtmp, "wb").write(gmem)
        gnames = set()
        for l in subprocess.run(["nm", "-o", gtmp], capture_output=True, text=True).stdout.splitlines():
            n = l.split()[-1]
            if n.startswith("rumpns_"):
                gnames.add(n[7:])
        os.unlink(gtmp)
        names = set()
        for l in subprocess.run(["nm", "-go", dst], capture_output=True, text=True).stdout.splitlines():
            n = l.split()[-1]
            # a kernel member (gcc renamed something in it) takes NetBSD's
            # whole rule; a host-side rumpcomp_user member takes none
            if gnames and not skip.match(n):
                names.add(n)
        if names:
            tab = dst + ".rename"
            with open(tab, "w") as t:
                for n in sorted(names):
                    t.write("%s rumpns_%s\n" % (n, n))
            subprocess.run(["objcopy", "--redefine-syms", tab, dst], check=True)
            os.unlink(tab)
        have.append(m)
    out = os.path.join(work, a)
    if os.path.exists(out):
        os.unlink(out)
    if have:
        subprocess.run(["ar", "crs", out] + have, cwd=wdir, check=True)
    print("%-60s %3d/%3d pxx members" % (a, len(have), len(members)))
    for m, src in missing:
        print("    missing %s (%s)" % (m, src))
    total_missing += len(missing)
sys.exit(1 if total_missing else 0)
