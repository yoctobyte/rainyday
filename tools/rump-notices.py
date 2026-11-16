#!/usr/bin/env python3
"""rump-notices.py LOG OLDTREE NEWTREE LIBDIR...: the copyright and licence
comments of every NetBSD source file a gcc rump build compiled into the
given libraries, for drivers/rumpnic/NOTICE.netbsd (docs/rump-nic.md).
LOG: the build's compile commands, one per line, "cd OBJDIR && ... -c SRC
-o OBJ"; OLDTREE: the NetBSD tree as the log names it, NEWTREE: where it is
now; LIBDIR: obj-relative library directories (lib/librump, ...). Prints
the acknowledgements the advertising clauses ask for, then each distinct
notice once with the files it covers."""
import os
import re
import shlex
import sys

log, old, new = sys.argv[1], sys.argv[2].rstrip("/"), sys.argv[3].rstrip("/")
libs = sys.argv[4:]
srcs = set()
for line in open(log):
    if not line.startswith("cd ") or " -c " not in line:
        continue
    d, _, rest = line.partition(" && ")
    d = d[3:].strip()
    if not any(d.endswith("/obj/" + l) for l in libs):
        continue
    for t in shlex.split(rest):
        if re.search(r"\.[cS]$", t) and not t.startswith("-"):
            p = os.path.normpath(os.path.join(d, t))
            if p.startswith(old + "/"):
                srcs.add(new + p[len(old):])

notices = {}
missing = []
for s in sorted(srcs):
    if not os.path.exists(s):
        missing.append(s)
        continue
    text = open(s, errors="replace").read()
    blocks = []
    for m in re.finditer(r"/\*.*?\*/", text[:40000], re.S):
        b = m.group(0)
        if re.search(r"copyright", b, re.I) or re.search(r"redistribution", b, re.I):
            blocks.append("\n".join(l.rstrip() for l in b.splitlines()))
        elif blocks:
            break
    key = "\n\n".join(blocks) if blocks else "(no copyright notice in the file)"
    notices.setdefault(key, []).append(os.path.relpath(s, new))

acks = set()
for key in notices:
    for m in re.finditer(r"following\s+acknowle?dge?ment:\s*(.*?)(?:\n\s*\*?\s*\n|\n\s*\*?\s*\d\.)", key, re.S):
        a = " ".join(w.strip(" *\t`'\"") for w in m.group(1).split())
        a = re.sub(r"\s+", " ", a).split(" Neither the name")[0].strip(" `'\"")
        if a:
            acks.add(a)
print("NetBSD source files in this binary: %d; distinct notices: %d" % (len(srcs) - len(missing), len(notices)))
if acks:
    print("\nThe acknowledgements their advertising clauses ask for:\n")
    for a in sorted(acks):
        print("  " + a)
if missing:
    print("not found in the tree: %d" % len(missing), file=sys.stderr)
for key, files in sorted(notices.items(), key=lambda kv: kv[1][0]):
    print("\n" + "=" * 72)
    for f in files:
        print("src/" + f)
    print()
    print(key)
