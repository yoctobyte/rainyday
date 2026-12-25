# apps-check python32 (0200): import _datetime leaves all eight x87 registers tagged full once (the next
# exp(-0.5) NaN); no math function, stub, exception continued or thread does. python312.dll also imports
# ucrtbase's _CI functions (their arguments on the x87 stack, MSVC's intrinsics' helpers): each called through a
# small thunk, 8 times, then exp(-0.5); information
import ctypes, struct
crt = ctypes.cdll.ucrtbase
k32 = ctypes.windll.kernel32
crt.exp.restype = ctypes.c_double
crt.exp.argtypes = [ctypes.c_double]
k32.VirtualAlloc.restype = ctypes.c_void_p
k32.VirtualAlloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_uint]
k32.GetProcAddress.restype = ctypes.c_void_p
k32.GetProcAddress.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
def check(tag):
    e = [crt.exp(-0.5) for i in range(3)]
    print("pymath:", tag, "nan" if any(x != x for x in e) else "ok", e, "sw %08x" % (crt._statusfp() & 0xFFFFFFFF))
    crt._clearfp()
check("start")
mem = k32.VirtualAlloc(None, 4096, 0x3000, 0x40)
for i, (name, n) in enumerate((("_CIfmod", 2), ("_CIatan2", 2), ("_CIcosh", 1), ("_CIsinh", 1), ("_CItanh", 1),
                               ("_CIexp", 1), ("_CIlog", 1), ("_CIpow", 2), ("_CIsqrt", 1))):
    fn = k32.GetProcAddress(crt._handle, name.encode())
    if not fn:
        print("pymath:", name, "not exported"); continue
    code = b"\xdd\x44\x24\x04" + (b"\xdd\x44\x24\x0c" if n == 2 else b"") + b"\xb8" + struct.pack("<I", fn) + b"\xff\xd0\xc3"
    at = mem + 64 * i
    ctypes.memmove(at, code, len(code))
    f = ctypes.CFUNCTYPE(ctypes.c_double, *([ctypes.c_double] * n))(at)
    args = (7.5, 2.0) if n == 2 else (0.5,)
    r = [f(*args) for k in range(8)][0]
    print("pymath:", name, args, "->", r)
    check(name)
import _datetime; check("import _datetime")
