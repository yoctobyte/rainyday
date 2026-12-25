# apps-check python32 (0200): import _datetime left all eight x87 registers tagged full once (the next exp(-0.5)
# NaN 0xfff8..., then fine: ucrtbase's exp is SSE2, x87 only its return). No math function or stub does it. Is it a
# context restore (an exception continued: NtContinue through WoW64), its x87 tag word converted wrongly? Each,
# then exp(-0.5); information
import ctypes, ctypes.wintypes as w
crt = ctypes.cdll.ucrtbase
k32 = ctypes.windll.kernel32
crt.exp.restype = ctypes.c_double
crt.exp.argtypes = [ctypes.c_double]
def check(tag):
    e = [crt.exp(-0.5) for i in range(3)]
    print("pymath:", tag, "nan" if any(x != x for x in e) else "ok", e, "sw %08x" % (crt._statusfp() & 0xFFFFFFFF))
    crt._clearfp()
check("start")
HANDLER = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p)
seen = []
def vh(p):
    code = ctypes.cast(ctypes.cast(p, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_uint))[0]
    if code == 0xE0000001:
        seen.append(code)
        return -1                       # EXCEPTION_CONTINUE_EXECUTION
    return 0
h = HANDLER(vh)
k32.AddVectoredExceptionHandler(1, h)
for i in range(2):
    k32.RaiseException(0xE0000001, 0, 0, None)
    check("RaiseException continued %d (seen %d)" % (i, len(seen)))
k32.OutputDebugStringA(b"pymath\n"); check("OutputDebugStringA")
th = k32.GetCurrentThread()
check("GetCurrentThread")
import threading
t = threading.Thread(target=lambda: None); t.start(); t.join(); check("a thread")
import _datetime; check("import _datetime")
