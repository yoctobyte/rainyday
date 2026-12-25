# apps-check python32 (0200): after import _datetime the x87 stack held 7 values, an underflow flagged (tag b412,
# sw 3843), so the next exp(-0.5) was NaN. Every math function python312.dll imports, each called 4 times, the
# x87 environment read after (a thunk: fnstenv); any that changes TOP or the tag word is named; information
import ctypes, struct
crt = ctypes.cdll.ucrtbase
k32 = ctypes.windll.kernel32
k32.VirtualAlloc.restype = ctypes.c_void_p
k32.VirtualAlloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_uint]
k32.GetProcAddress.restype = ctypes.c_void_p
k32.GetProcAddress.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
mem = k32.VirtualAlloc(None, 65536, 0x3000, 0x40)
code = b"\x8b\x44\x24\x04\xd9\x30\xd9\x20\xc3"          # mov eax,[esp+4]; fnstenv [eax]; fldenv [eax]; ret
ctypes.memmove(mem, code, len(code))
envf = ctypes.CFUNCTYPE(None, ctypes.c_void_p)(mem)
def env():
    b = ctypes.create_string_buffer(28)
    envf(b)
    cw, sw, tw = struct.unpack_from("<HxxHxxHxx", b.raw)
    return sw, tw
fninit = mem + 64
ctypes.memmove(fninit, b"\xdb\xe3\xc3", 3)
reset = ctypes.CFUNCTYPE(None)(fninit)
slot = [mem + 128]
def sse2(name, n):                                    # xmm0 (and xmm1) in, xmm0 out, as MSVC calls them
    fn = k32.GetProcAddress(crt._handle, name.encode())
    if not fn:
        return None
    c = b"\xf2\x0f\x10\x44\x24\x04" + (b"\xf2\x0f\x10\x4c\x24\x0c" if n == 2 else b"") + b"\xb8" + struct.pack("<I", fn) + \
        b"\xff\xd0\x83\xec\x08\xf2\x0f\x11\x04\x24\xdd\x04\x24\x83\xc4\x08\xc3"
    at = slot[0]; slot[0] += 64
    ctypes.memmove(at, c, len(c))
    return ctypes.CFUNCTYPE(ctypes.c_double, *([ctypes.c_double] * n))(at)
D, I, P = ctypes.c_double, ctypes.c_int, ctypes.c_void_p
tests = [("acos", D, [D], (0.5,)), ("acosh", D, [D], (2.0,)), ("asin", D, [D], (0.5,)), ("asinh", D, [D], (0.5,)),
         ("atan", D, [D], (0.5,)), ("atanh", D, [D], (0.5,)), ("cbrt", D, [D], (8.0,)), ("ceil", D, [D], (2.5,)),
         ("copysign", D, [D, D], (2.5, -1.0)), ("cos", D, [D], (0.5,)), ("cosh", D, [D], (0.5,)), ("_dclass", I, [D], (2.5,)),
         ("erf", D, [D], (0.5,)), ("erfc", D, [D], (0.5,)), ("exp", D, [D], (0.5,)), ("exp2", D, [D], (0.5,)),
         ("expm1", D, [D], (0.5,)), ("fabs", D, [D], (-2.5,)), ("_fdclass", I, [ctypes.c_float], (2.5,)), ("floor", D, [D], (2.5,)),
         ("fma", D, [D, D, D], (2.0, 3.0, 1.0)), ("frexp", D, [D, P], (2.5, ctypes.byref(I()))), ("hypot", D, [D, D], (3.0, 4.0)),
         ("ldexp", D, [D, I], (2.5, 3)), ("log1p", D, [D], (0.5,)), ("log2", D, [D], (8.0,)), ("modf", D, [D, P], (2.5, ctypes.byref(D()))),
         ("nextafter", D, [D, D], (1.0, 2.0)), ("round", D, [D], (2.5,)), ("sin", D, [D], (0.5,)), ("sinh", D, [D], (0.5,)),
         ("sqrt", D, [D], (2.0,)), ("tan", D, [D], (0.5,)), ("tanh", D, [D], (0.5,)), ("__fpe_flt_rounds", I, [], ()),
         ("strtod", D, [ctypes.c_char_p, P], (b"1.5", None)), ("atof", D, [ctypes.c_char_p], (b"1.5",))]
for name, res, args, vals in tests:
    f = getattr(crt, name, None)
    if f is None:
        print("pymath:", name, "absent"); continue
    f.restype, f.argtypes = res, args
    reset(); s0 = env()
    r = [f(*vals) for i in range(4)][0]
    s = env()
    print("pymath:", name, r, "x87 sw %04x tag %04x" % s, "LEAKS" if s[1] != 0xffff else "")
for name, n in (("cos", 1), ("exp", 1), ("log10", 1), ("log", 1), ("pow", 2), ("sin", 1), ("sqrt", 1), ("tan", 1)):
    f = sse2("_libm_sse2_%s_precise" % name, n)
    if f is None:
        print("pymath: _libm_sse2_%s_precise absent" % name); continue
    reset()
    r = [f(*((0.5, 2.0) if n == 2 else (0.5,))) for i in range(4)][0]
    s = env()
    print("pymath: _libm_sse2_%s_precise" % name, r, "x87 sw %04x tag %04x" % s, "LEAKS" if s[1] != 0xffff else "")
reset(); import _datetime; print("pymath: import _datetime x87 sw %04x tag %04x" % env())
