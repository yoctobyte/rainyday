# apps-check python32 (0200): random's constants after each of pyhello's imports, one at a time, with the CRT's
# floating-point control word (ucrtbase's _controlfp) and the status word (_statusfp); information
import math, struct, importlib
try:
    import ctypes
    crt = ctypes.cdll.ucrtbase
    cw = lambda: "cw %08x sw %08x" % (crt._controlfp(0, 0) & 0xFFFFFFFF, crt._statusfp() & 0xFFFFFFFF)
except Exception as e:
    cw = lambda: "no ctypes (%s)" % e
def check(after):
    try:
        r = math.exp(-0.5) * 4 / math.sqrt(2.0)
        print("pymath: after", after, "ok", r, cw())
    except Exception as e:
        print("pymath: after", after, "raised", e, cw())
check("start")
for m in ("hashlib", "json", "lzma", "os", "socket", "sqlite3", "subprocess", "sys", "threading", "time", "zlib", "tempfile"):
    try:
        importlib.import_module(m)
    except Exception as e:
        print("pymath: import", m, "raised", e)
    check(m)
