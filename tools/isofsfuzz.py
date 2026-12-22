#!/usr/bin/env python3
"""tools/isofsfuzz.py [SEED [SECONDS]]: damaged ISO 9660 images read whole by
drivers/isofs (isofs -t), built with gcc's address and undefined-behaviour
sanitizers (ticket 0173). Bytes, both-endian numbers and whole sectors of a
small Rock Ridge and Joliet image's directories are changed at random; the
program must end by itself, with 0 or 1, and the sanitizers quiet. A finding's
image is kept and named. Runs here, no kernel: the parser is plain C.
Needs gcc, xorriso. Prints "isofsfuzz: ok (N images)"."""
import os, random, shutil, subprocess, sys, tempfile, time

seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
secs = int(sys.argv[2]) if len(sys.argv) > 2 else 50
top = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
d = tempfile.mkdtemp(prefix="rainyday-isofsfuzz.")
exe, tree = d + "/isofs", d + "/t"
subprocess.run(["gcc", "-g", "-O1", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                "-I" + top + "/include/uapi", "-o", exe, top + "/drivers/isofs/isofs.c",
                top + "/drivers/lib/confine.c"], check=True)
os.makedirs(tree + "/a/b/c/d/e/f/g/h/i/j")
for i in range(60):
    open(tree + "/file with a longer name %d" % i, "w").write("x" * i * 40)
open(tree + "/a/" + "n" * 250, "w").write("long")
open(tree + "/a/b/c/d/e/f/g/h/i/j/k", "w").write("deep")
os.symlink("../" * 20 + "y" * 200 + "/" + "z" * 240, tree + "/link")
base = []
for o in (["-R", "-J", "-joliet-long"], ["--norock", "-J"], ["-R"]):
    f = d + "/base.iso"
    subprocess.run(["xorriso", "-as", "mkisofs", "-quiet", *o, "-o", f, tree], check=True, stderr=subprocess.DEVNULL)
    base.append(open(f, "rb").read())
SIGS = [b"SP", b"CE", b"NM", b"SL", b"PX", b"TF", b"CL", b"RE", b"ST", b"ZF"]
r = random.Random(seed)
end = time.time() + secs
n = 0
codes = {0: 0, 1: 0}
while time.time() < end:
    b = bytearray(r.choice(base))
    # the places that say something: sectors holding records or entries
    live = [s for s in range(16, len(b) // 2048) if any(b[s * 2048:s * 2048 + 2048].find(x) >= 0 for x in (b"PX", b"NM", b"CD001", b"SL"))
            or (b[s * 2048] == 34 and b[s * 2048 + 32] == 1)]
    for _ in range(r.choice((1, 1, 2, 4, 16, 64))):
        s = r.choice(live) * 2048
        k = r.randrange(7)
        if k == 0:
            b[s + r.randrange(2048)] = r.randrange(256)
        elif k == 1:
            b[s + r.randrange(2048)] ^= 1 << r.randrange(8)
        elif k == 2:
            at = s + r.randrange(2044)
            b[at:at + 4] = r.choice((0, 1, 16, r.choice(live), 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, len(b) // 2048)).to_bytes(4, "little")
        elif k in (3, 4):               # an entry's length, flags or fields
            sig = r.choice(SIGS)
            at = b.find(sig, s, s + 2048)
            if at >= 0 and at + 8 < s + 2048:
                b[at + r.choice((2, 2, 4, 5, 6, 7))] = r.choice((0, 1, 2, 3, 4, 5, 8, 255, r.randrange(256)))
        elif k == 5:                    # one kind of entry becomes another
            at = b.find(r.choice(SIGS), s, s + 2048)
            if at >= 0:
                b[at:at + 2] = r.choice(SIGS)
        else:
            o = r.choice(live) * 2048
            b[s:s + 2048] = b[o:o + 2048]
    f = d + "/f.iso"
    open(f, "wb").write(b)
    opt = r.choice(([], [], ["-o", "norock"], ["-o", "norock,nojoliet"]))
    try:
        p = subprocess.run([exe, "-t", *opt, f], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=20)
        why = "" if p.returncode in (0, 1) and b"Sanitizer" not in p.stderr and b"runtime error" not in p.stderr else p.stderr.decode(errors="replace")[-1500:]
        codes[p.returncode] = codes.get(p.returncode, 0) + 1
    except subprocess.TimeoutExpired:
        why = "no end after 20 s"
    n += 1
    if why:
        keep = "/tmp/isofsfuzz-%d-%d.iso" % (seed, n)
        shutil.copy(f, keep)
        print("isofsfuzz: seed %d image %d (%s, options %s):\n%s" % (seed, n, keep, opt, why))
        shutil.rmtree(d)
        sys.exit(1)
shutil.rmtree(d)
print("isofsfuzz: ok (%d images, %d read whole, %d with errors; seed %d)" % (n, codes[0], codes[1], seed))
