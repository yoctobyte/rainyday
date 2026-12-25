# apps-check python32 (0200): after import sqlite3 (pyhello's math domain error, random's constants, follows it),
# ucrtbase's exp(-0.5) a few times through ctypes: each result and errno, the status word, then again after
# _clearfp; then math.exp the same; information
import ctypes, math, struct
crt = ctypes.cdll.ucrtbase
crt.exp.restype = ctypes.c_double
crt.exp.argtypes = [ctypes.c_double]
crt._errno.restype = ctypes.POINTER(ctypes.c_int)
sw = lambda: "sw %08x" % (crt._statusfp() & 0xFFFFFFFF)
def probe(tag):
    for i in range(3):
        crt._errno()[0] = 0
        r = crt.exp(-0.5)
        print("pymath:", tag, i, "crt exp", r, struct.pack("<d", r).hex(), "errno", crt._errno()[0], sw())
    for i in range(3):
        try:
            print("pymath:", tag, i, "math.exp", math.exp(-0.5), sw())
        except Exception as e:
            print("pymath:", tag, i, "math.exp raised", e, sw())
probe("start")
import sqlite3
probe("sqlite3")
crt._clearfp()
probe("clearfp")
