# apps-check python32 (0200): import _datetime makes the next exp(-0.5) NaN once; no math function, _CI function,
# stub, exception continued or thread does. The x87 environment (fnstenv: control, status with TOP, tag word)
# and MXCSR read by a thunk before and after the import, before any exp; information
import ctypes, struct
crt = ctypes.cdll.ucrtbase
k32 = ctypes.windll.kernel32
crt.exp.restype = ctypes.c_double
crt.exp.argtypes = [ctypes.c_double]
k32.VirtualAlloc.restype = ctypes.c_void_p
k32.VirtualAlloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_uint, ctypes.c_uint]
mem = k32.VirtualAlloc(None, 4096, 0x3000, 0x40)
# mov eax, [esp+4]; fnstenv [eax]; fldenv [eax]; stmxcsr [eax+28]; ret
code = b"\x8b\x44\x24\x04\xd9\x30\xd9\x20\x0f\xae\x58\x1c\xc3"
ctypes.memmove(mem, code, len(code))
env = ctypes.CFUNCTYPE(None, ctypes.c_void_p)(mem)
def state(tag):
    b = ctypes.create_string_buffer(32)
    env(b)
    cw, sw, tw = struct.unpack_from("<HxxHxxHxx", b.raw)
    mx = struct.unpack_from("<I", b.raw, 28)[0]
    print("pymath:", tag, "x87 cw %04x sw %04x (TOP %d) tag %04x, mxcsr %08x" % (cw, sw, (sw >> 11) & 7, tw, mx))
state("start")
import _datetime
state("after import _datetime")
print("pymath: exp", [crt.exp(-0.5) for i in range(2)])
state("after exp")
