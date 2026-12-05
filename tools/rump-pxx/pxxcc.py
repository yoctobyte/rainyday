#!/usr/bin/env python3
"""Replay the gcc compile commands logged by the wrapper through pxx.

usage: pxxcc.py CC_LOG OUTDIR [extra pxx args...]
Writes OUTDIR/results.tsv (src, rc, first error, object, cwd) and per-file
logs. Objects are named md5(cwd NUL src)[:8]_base.o (a source compiled in
two directories is two objects). PXX (default ~/pxx-frozen/latest), JOBS.

From frank-user's ~/rump-pxx-work/pxxcc_s2.py (2026-11-18, ticket 0050),
taken as it was; tools/rump-pxx-build.sh runs it.
"""
import os, shlex, subprocess, sys, concurrent.futures as cf, hashlib, json

PXX = os.environ.get("PXX") or os.path.expanduser("~/pxx-frozen/latest/compiler/pascal26")
log, outdir = sys.argv[1], sys.argv[2]
extra = sys.argv[3:]
post = []
if "::" in extra:
    k = extra.index("::"); post = extra[k+1:]; extra = extra[:k]
os.makedirs(outdir, exist_ok=True)

def translate(cwd, argv):
    args, src, i = [], None, 0
    incs = []                       # -include files, found once the -I path is known
    a = argv[1:]
    while i < len(a):
        x = a[i]
        def nxt():
            nonlocal i
            i += 1
            return a[i]
        if x in ("-I", "-D", "-U", "-include", "-imacros", "-isystem", "-o", "-MF", "-MT", "-x"):
            v = nxt()
            if x == "-I" or x == "-isystem":
                args.append("-I" + os.path.normpath(os.path.join(cwd, v)))
            elif x == "-D":
                args.append("-D" + v)
            elif x == "-U":
                args.append("-U" + v)
            elif x in ("-include", "-imacros"):
                incs.append(v)
        elif x.startswith("-I"):
            args.append("-I" + os.path.normpath(os.path.join(cwd, x[2:])))
        elif x.startswith("-D") or x.startswith("-U"):
            args.append(x)
        elif x == "-nostdinc":
            args.append("-nostdinc")
        elif x == "-fcommon":
            args.append("-fcommon")
        elif x == "-m32":
            args.append("--target=i386")    # (for .S only: dropped for C below)
        elif x.startswith("-"):
            pass  # -O2 -g -W* -f* -m* -std=* -c : no pxx equivalent, dropped
        elif x.endswith(".c") or x.endswith(".S"):
            src = os.path.normpath(os.path.join(cwd, x))
        i += 1
    # as gcc: a relative -include from the cwd, else the first -I directory
    # that has it (drivers/gpu's `-include rd-nouveau.h`; frank-user, 2026-11-27)
    dirs = [x[2:] for x in args if x.startswith("-I")]
    for v in incs:
        p = os.path.normpath(os.path.join(cwd, v))
        if not os.path.isabs(v) and not os.path.exists(p):
            p = next((os.path.join(d, v) for d in dirs if os.path.exists(os.path.join(d, v))), p)
        args += ["-include", p]
    return src, args

jobs = []
seen = set()
for line in open(log):
    line = line.strip()
    if not line.startswith("cd "):
        continue
    cdpart, _, cmd = line.partition(" && ")
    cwd = shlex.split(cdpart)[1]
    argv = shlex.split(cmd)
    if "-c" not in argv or "-E" in argv or "-M" in argv or "-MM" in argv:
        continue
    src, args = translate(cwd, argv)
    if src is None or (cwd, src) in seen:
        continue
    seen.add((cwd, src))
    jobs.append((cwd, src, args))

def run(job):
    cwd, src, args = job
    tag = hashlib.md5((cwd + chr(0) + src).encode()).hexdigest()[:8]
    base = os.path.basename(src)
    obj = os.path.join(outdir, "obj", tag + "_" + base[:-2] + ".o")
    os.makedirs(os.path.dirname(obj), exist_ok=True)
    if os.environ.get("ONLY_S") and not src.endswith(".S"):
        return (src, "skip", "", obj, cwd)
    if src.endswith(".S"):
        # the target only from the extra args (GRUB's i386 .S was built as
        # x86-64 without it; frank-user, 2026-12-05), or gcc's -m32
        tgt = [x for x in extra if x.startswith("--target")]
        if tgt:
            args = [x for x in args if not x.startswith("--target")]
        cmd = ["nice", "-n", "19", PXX, "--emit-obj"] + tgt + args + [src, obj]
    else:
        args = [x for x in args if not x.startswith("--target")]
        cmd = ["nice", "-n", "19", PXX, "--emit-obj"] + extra + args + [x for x in post if "-nostdinc" in args or "empty-crtl" not in x] + [src, obj]
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=600)
        out, rc = p.stdout + p.stderr, p.returncode
    except subprocess.TimeoutExpired:
        out, rc = "TIMEOUT", 124
    with open(os.path.join(outdir, "logs", tag + "_" + base + ".log"), "w") as f:
        f.write(" ".join(shlex.quote(c) for c in cmd) + "\n" + out)
    first = ""
    lines = out.splitlines()
    for k, l in enumerate(lines):
        if "error" in l or "TIMEOUT" in l or "fatal" in l.lower():
            first = l.strip()
            if k + 1 < len(lines) and "near:" in lines[k + 1]:
                first += " || " + lines[k + 1].strip()
            break
    if rc != 0 and not first:
        first = (lines[-1] if lines else "no output") + " (rc=%d)" % rc
    return (src, rc, first, obj, cwd)

os.makedirs(os.path.join(outdir, "logs"), exist_ok=True)
with cf.ThreadPoolExecutor(int(os.environ.get("JOBS", "3"))) as ex, open(os.path.join(outdir, "results.tsv"), "w") as f:
    for src, rc, first, obj, cwd in ex.map(run, jobs):
        f.write("%s\t%s\t%s\t%s\t%s\n" % (src, rc, first.replace("\t", " "), obj, os.path.normpath(cwd)))
        f.flush()
print("files:", len(jobs))
