# apps-check python32 (0200): after import sqlite3 one exp(-0.5) was NaN 0xfff8... (the x87 stack full); no math
# function sqlite3 imports leaks. Which event leaves the x87 registers full: each, then exp(-0.5); information
import ctypes, os, struct, sys, time
crt = ctypes.cdll.ucrtbase
crt.exp.restype = ctypes.c_double
crt.exp.argtypes = [ctypes.c_double]
def check(tag):
    e = [crt.exp(-0.5) for i in range(3)]
    print("pymath:", tag, "nan" if any(x != x for x in e) else "ok", e, "sw %08x" % (crt._statusfp() & 0xFFFFFFFF))
    crt._clearfp()
check("start")
def deep(n):
    return deep(n - 1) + 1 if n else 0
sys.setrecursionlimit(20000)
deep(5000); check("deep recursion (the stack grown)")
try:
    ctypes.string_at(0, 1)
except OSError as e:
    pass
check("access violation caught (SEH)")
time.sleep(0.05); check("sleep")
with open("C:/apps/pymath.tmp", "w") as f:
    f.write("x" * 100000)
os.remove("C:/apps/pymath.tmp"); check("file I/O")
import _sqlite3; check("import _sqlite3")
import collections.abc; check("import collections.abc")
import _datetime; check("import _datetime")
import datetime; check("import datetime")
d = datetime.datetime(2026, 12, 25, 12, 0, 0); check("datetime(...)")
d.timestamp(); check("datetime.timestamp()")
datetime.datetime.fromtimestamp(1.5e9); check("datetime.fromtimestamp()")
import sqlite3.dbapi2; check("import sqlite3.dbapi2")
import sqlite3; check("import sqlite3")
