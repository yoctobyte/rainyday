#!/usr/bin/env python3
"""drivers/gpu/mkfirmware.py CLONE [TAG] > drivers/gpu/firmware.txt

The table of graphics firmware rainyday-gpu-firmware fetches from: linux-firmware's files for
radeon, amdgpu, i915 and nouveau at one release, with git's own checksum of each and the licence
its WHENCE gives. The files themselves are nobody's to build and are not in our images; each is
fetched by the machine that needs it. CLONE needs no contents:
  git clone --filter=blob:none --no-checkout --depth 1 -b TAG \\
    https://gitlab.com/kernel-firmware/linux-firmware.git CLONE
A line: NAME BLOB LICENCE [PATH], PATH where the file is if not at NAME (WHENCE's links)."""
import os
import posixpath
import re
import subprocess
import sys

clone = sys.argv[1]
git = lambda *a: subprocess.run(["git", "-C", clone, *a], check=True, capture_output=True, text=True).stdout
tag = sys.argv[2] if len(sys.argv) > 2 else git("describe", "--tags", "HEAD").strip()
blob = {}
for l in git("ls-tree", "-r", "HEAD").splitlines():
    meta, path = l.split("\t", 1)
    blob[path] = meta.split()[2]
want = re.compile(r"^(radeon|amdgpu|i915|nvidia)/[A-Za-z0-9_./+-]+$")
rows, used, dirs = {}, set(), []
texts = {posixpath.basename(p): p for p in blob if re.match(r"(.*/)?LICEN[CS]E[.S]", p)}
for sec in re.split(r"\n-{20,}\n", git("show", "HEAD:WHENCE")):
    m = re.search(r"Licen[cs]e: *(.*(?:\n[^\n]+)*)", sec)
    lic = re.search(r"\bLICEN[CS]E\.[A-Za-z0-9_-]+", m.group(1)) if m else None
    lic = lic.group(0) if lic and lic.group(0) in texts else "MIT" if m and re.match(r"MIT\b", m.group(1)) else "WHENCE"
    for kind, name, to in re.findall(r"^(File|Link): *\"?([^\s\"]+)\"?(?: *-> *(\S+))?", sec, re.M):
        path = name if kind == "File" else posixpath.normpath(posixpath.join(posixpath.dirname(name), to))
        # (not NVIDIA's own driver's GSP images, and not its phone chips: nouveau here never loads them)
        if not want.match(name) or re.match(r"nvidia/(\d{3}\.|tegra|gk20a|gm20b|gp10b)", name):
            continue
        if path not in blob and any(b.startswith(path + "/") for b in blob):
            dirs.append((name, path, lic))              # (a chip that has another's files)
            continue
        if path not in blob:
            print("mkfirmware: %s: %s is not in the tree" % (name, path), file=sys.stderr)
            continue
        rows[name] = (blob[path], lic, path)
        used.add(lic)
for name, path, lic in dirs:
    for n in [n for n in rows if n.startswith(path + "/")]:
        rows.setdefault(name + n[len(path):], rows[n])
print("# linux-firmware %s: NAME BLOB LICENCE [PATH] (drivers/gpu/mkfirmware.py)" % tag)
print("tag %s" % tag)
for lic in sorted((used - {"MIT"}) | {"WHENCE"}):
    path = texts.get(lic, lic)
    print("%s %s -" % (lic, blob[path]), *([path] if path != lic else []))
for n in sorted(rows):
    b, lic, path = rows[n]
    print(n, b, lic, *([path] if path != n else []))
