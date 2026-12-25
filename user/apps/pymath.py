# apps-check python32 (0200): the i386 C runtime's math, as CPython calls it. ReactOS patches 0062 (ldexp left an
# x87 register full per call: import _datetime filled all eight, random's exp(-0.5) was NaN), 0063 (_CIfmod,
# _CIatan2, _CIpow's arguments swapped) and 0064 (the C99 functions that were stubs; exp2). Prints "pymath: all ok"
import math, struct, ctypes
def x87():                              # (the x87 environment: control, status, tag words; a full stack's NaN shows here)
    try:
        k = ctypes.windll.kernel32
        k.VirtualAlloc.restype = ctypes.c_void_p
        k.VirtualAlloc.argtypes = (ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_uint32)
        code = (b"\xd9\x31\xd9\x21\xc3" if ctypes.sizeof(ctypes.c_void_p) == 8 else   # fnstenv [rcx]; fldenv [rcx] (as it was)
                b"\x8b\x44\x24\x04\xd9\x30\xd9\x20\xc3")
        p = k.VirtualAlloc(None, 4096, 0x3000, 0x40)
        ctypes.memmove(p, code, len(code))
        env = (ctypes.c_uint32 * 7)()
        ctypes.CFUNCTYPE(None, ctypes.c_void_p)(p)(ctypes.addressof(env))
        return "cw %#x sw %#x tw %#x" % (env[0] & 0xFFFF, env[1] & 0xFFFF, env[2] & 0xFFFF)
    except Exception as e:
        return "not read (%s)" % e
print("pymath: x87", x87())
want = [("exp(-0.5)", lambda: math.exp(-0.5), 0.6065306597126334), ("ldexp(2.5, 3)", lambda: math.ldexp(2.5, 3), 20.0),
        ("fmod(7.5, 2)", lambda: math.fmod(7.5, 2.0), 1.5), ("atan2(7.5, 2)", lambda: math.atan2(7.5, 2.0), 1.3101939350475555),
        ("pow(7.5, 2)", lambda: math.pow(7.5, 2.0), 56.25), ("7.5 ** 0.5", lambda: 7.5 ** 0.5, 2.7386127875258306),
        ("cbrt(27)", lambda: math.cbrt(27.0), 3.0), ("erf(0.5)", lambda: math.erf(0.5), 0.5204998778130465),
        ("erfc(0.5)", lambda: math.erfc(0.5), 0.4795001221869535), ("expm1(1e-10)", lambda: math.expm1(1e-10), 1.00000000005e-10),
        ("log1p(1e-10)", lambda: math.log1p(1e-10), 9.9999999995e-11), ("acosh(2)", lambda: math.acosh(2.0), 1.3169578969248166),
        ("asinh(0.5)", lambda: math.asinh(0.5), 0.48121182505960347), ("atanh(0.5)", lambda: math.atanh(0.5), 0.5493061443340549),
        ("exp2(0.5)", lambda: math.exp2(0.5), 1.4142135623730951), ("gamma(5)", lambda: math.gamma(5.0), 24.0),
        ("lgamma(10)", lambda: math.lgamma(10.0), 12.801827480081469)]
bad = 0
for name, f, exp in want:
    try:
        got = f()
    except Exception as e:
        got = "%s (x87 %s)" % (e, x87())
    ok = not isinstance(got, str) and abs(got - exp) <= 4e-16 * max(abs(exp), 1e-300) * 4
    bad += not ok
    print("pymath:", name, got, "ok" if ok else "BAD, want %r" % exp)
import _datetime, random                # (the old failure: random's constants after _datetime)
for i in range(3):
    if math.exp(-0.5) != 0.6065306597126334:
        bad += 1; print("pymath: exp(-0.5) after import _datetime BAD")
print("pymath: random", random.Random(1).random())
print("pymath: all ok" if not bad else "pymath: %d BAD" % bad)
