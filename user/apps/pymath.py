# apps-check python32 (0200): import _datetime left the x87 registers full once (exp(-0.5) NaN 0xfff8...). The
# i386 ucrtbase's stubs python312.dll imports (__control87_2, __fpe_flt_rounds, expm1) and its other math
# functions, each called, then exp(-0.5); information
import ctypes, struct
crt = ctypes.cdll.ucrtbase
crt.exp.restype = ctypes.c_double
crt.exp.argtypes = [ctypes.c_double]
def check(tag):
    e = [crt.exp(-0.5) for i in range(3)]
    print("pymath:", tag, "nan" if any(x != x for x in e) else "ok", e, "sw %08x" % (crt._statusfp() & 0xFFFFFFFF))
    crt._clearfp()
check("start")
a, b = ctypes.c_uint(0), ctypes.c_uint(0)
for i in range(3):
    try:
        r = crt.__control87_2(0x10000, 0x30000, ctypes.byref(a), None)
        print("pymath: __control87_2 ->", r, "x87 cw %08x" % a.value)
    except OSError as e:
        print("pymath: __control87_2 raised", e)
    check("__control87_2")
for name, args in (("__fpe_flt_rounds", ()), ("expm1", (0.5,)), ("round", (2.5,)), ("modf", (2.5, ctypes.byref(ctypes.c_double()))),
                   ("frexp", (2.5, ctypes.byref(ctypes.c_int()))), ("ldexp", (2.5, 3)), ("copysign", (2.5, -1.0)), ("fma", (2.0, 3.0, 1.0)),
                   ("cbrt", (8.0,)), ("hypot", (3.0, 4.0)), ("nextafter", (1.0, 2.0)), ("erf", (0.5,)), ("erfc", (0.5,)), ("exp2", (0.5,)),
                   ("log1p", (0.5,)), ("fabs", (-2.5,)), ("_dclass", (2.5,)), ("_fdclass", (ctypes.c_float(2.5),))):
    f = getattr(crt, name)
    f.restype = ctypes.c_double if name not in ("__fpe_flt_rounds", "_dclass", "_fdclass") else ctypes.c_int
    f.argtypes = [ctypes.c_double if isinstance(x, float) else type(x) if isinstance(x, (ctypes.c_float,)) else None for x in args] if all(isinstance(x, (float, ctypes.c_float)) for x in args) else None
    try:
        r = [f(*args) for i in range(8)][0]
        print("pymath:", name, r)
    except Exception as e:
        print("pymath:", name, "raised", e)
    check(name)
import _datetime; check("import _datetime")
