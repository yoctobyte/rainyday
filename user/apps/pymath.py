# apps-check python32 (0200): the i386 C runtime's math, as CPython calls it. ReactOS patches 0062 (ldexp left an
# x87 register full per call: import _datetime filled all eight, random's exp(-0.5) was NaN), 0063 (_CIfmod,
# _CIatan2, _CIpow's arguments swapped) and 0064 (the C99 functions that were stubs; exp2). Prints "pymath: all ok"
import math, struct
want = [("exp(-0.5)", math.exp(-0.5), 0.6065306597126334), ("ldexp(2.5, 3)", math.ldexp(2.5, 3), 20.0),
        ("fmod(7.5, 2)", math.fmod(7.5, 2.0), 1.5), ("atan2(7.5, 2)", math.atan2(7.5, 2.0), 1.3101939350475555),
        ("pow(7.5, 2)", math.pow(7.5, 2.0), 56.25), ("7.5 ** 0.5", 7.5 ** 0.5, 2.7386127875258306),
        ("cbrt(27)", math.cbrt(27.0), 3.0), ("erf(0.5)", math.erf(0.5), 0.5204998778130465),
        ("erfc(0.5)", math.erfc(0.5), 0.4795001221869535), ("expm1(1e-10)", math.expm1(1e-10), 1.00000000005e-10),
        ("log1p(1e-10)", math.log1p(1e-10), 9.9999999995e-11), ("acosh(2)", math.acosh(2.0), 1.3169578969248166),
        ("asinh(0.5)", math.asinh(0.5), 0.48121182505960347), ("atanh(0.5)", math.atanh(0.5), 0.5493061443340549),
        ("exp2(0.5)", math.exp2(0.5), 1.4142135623730951), ("gamma(5)", math.gamma(5.0), 24.0),
        ("lgamma(10)", math.lgamma(10.0), 12.801827480081469)]
bad = 0
for name, got, exp in want:
    ok = abs(got - exp) <= 4e-16 * max(abs(exp), 1e-300) * 4
    bad += not ok
    print("pymath:", name, got, "ok" if ok else "BAD, want %r" % exp)
import _datetime, random                # (the old failure: random's constants after _datetime)
for i in range(3):
    if math.exp(-0.5) != 0.6065306597126334:
        bad += 1; print("pymath: exp(-0.5) after import _datetime BAD")
print("pymath: random", random.Random(1).random())
print("pymath: all ok" if not bad else "pymath: %d BAD" % bad)
