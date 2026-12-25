# apps-check python32 (0200): after import sqlite3 one exp(-0.5) is NaN, 0xfff8...: the x87 stack was full (a
# stack overflow's indefinite). Which of the functions sqlite3 imports leaves x87 registers behind: each called
# 8 times through ctypes, then exp(-0.5), the status word cleared between; information
import ctypes, struct
crt = ctypes.cdll.ucrtbase
crt.exp.restype = ctypes.c_double
crt.exp.argtypes = [ctypes.c_double]
one = ("acos", "acosh", "asin", "asinh", "atan", "atanh", "ceil", "cos", "cosh", "exp", "floor", "log", "log10", "log2",
       "sin", "sinh", "sqrt", "tan", "tanh", "trunc")
two = ("atan2", "fmod", "pow")
for name in one + two:
    f = getattr(crt, name)
    f.restype = ctypes.c_double
    f.argtypes = [ctypes.c_double] * (1 if name in one else 2)
    crt._clearfp()
    args = (0.5,) if name in one else (0.5, 1.5)
    r = [f(*args) for i in range(8)][0]
    e = crt.exp(-0.5)
    print("pymath:", name, r, "then exp", e, "leaks" if e != e else "ok", "sw %08x" % (crt._statusfp() & 0xFFFFFFFF))
