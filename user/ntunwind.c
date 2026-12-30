/* ntunwind: RtlVirtualUnwind through chained unwind info (ReactOS patch 0086, 0234: it returned the first unwind
   info's slot as the handler, in a chained one a RUNTIME_FUNCTION, so Audacity 4's C++ exception through Qt6Gui.dll
   called mid-function). Hand-made tables in VirtualAlloc's memory registered with RtlAddFunctionTable: 0x10..0x20 a function
   (push rbx; an exception handler at 0x80), 0x20..0x30 its chained part. Unwound from 0x25: the handler must be
   0x80's, rbx and the return address the stack's.
   Then a growable table (Windows 8's, a JIT's: SpiderMonkey's, 0232; notext's over RtlInstallFunctionTableCallback):
   its first entry found, its second only after RtlGrowFunctionTable, neither after RtlDeleteGrowableFunctionTable.
   Prints "ntunwind: growable: added 0, first found, second 0 then found, deleted gone: right" (else wrong) */
#include <windows.h>

static HANDLE out;
static unsigned char *mem;            /* (VirtualAlloc's: outside the exe, whose own .pdata a lookup in it finds first) */

static void say(const char *s)
{
    DWORD n;
    WriteFile(out, s, lstrlenA(s), &n, 0);
}

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    mem = VirtualAlloc(0, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) {
        say("ntunwind: no memory\n");
        ExitProcess(1);
    }
    DWORD64 base = (DWORD64)mem;
    static const unsigned char primary[] = { 0x09, 1, 1, 0,  1, 0x30, 0, 0,  0x80, 0, 0, 0 };   /* (v1, EHANDLER; prolog 1;
                                           one code: at 1, push rbx; the handler's RVA) */
    static const unsigned char chained[] = { 0x21, 0, 0, 0,  0x10, 0, 0, 0,  0x20, 0, 0, 0,  0, 1, 0, 0 };   /* (v1,
                                           CHAININFO; no codes; the primary's RUNTIME_FUNCTION: 0x10, 0x20, 0x100) */
    memcpy(mem + 0x100, primary, sizeof primary);
    memcpy(mem + 0x140, chained, sizeof chained);
    static RUNTIME_FUNCTION table[2] = { { 0x10, 0x20, 0x100 }, { 0x20, 0x30, 0x140 } };
    if (!RtlAddFunctionTable(table, 2, base)) {
        say("ntunwind: table not added\n");
        ExitProcess(1);
    }
    static DWORD64 stack[4] = { 0x1111, 0x2222, 0, 0 };
    CONTEXT ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.Rip = base + 0x25;
    ctx.Rsp = (DWORD64)stack;
    DWORD64 img = 0;
    PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &img, 0);
    PVOID data = 0;
    DWORD64 frame = 0;
    PEXCEPTION_ROUTINE h = fe ? RtlVirtualUnwind(UNW_FLAG_EHANDLER, img, ctx.Rip, fe, &ctx, &data, &frame, 0) : 0;
    int ok = fe == &table[1] && img == base && (DWORD64)h == base + 0x80 && ctx.Rbx == 0x1111 && ctx.Rip == 0x2222;
    char b[200];
    wsprintfA(b, "ntunwind: entry %s, handler +%lx, rbx %lx, rip %lx: %s\n", fe == &table[1] ? "chained" : "other",
              h ? (unsigned long)((DWORD64)h - base) : 0ul, (unsigned long)ctx.Rbx, (unsigned long)ctx.Rip, ok ? "right" : "wrong");
    say(b);
    RtlDeleteFunctionTable(table);

    unsigned char *m2 = VirtualAlloc(0, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    static RUNTIME_FUNCTION grow[2] = { { 0x10, 0x20, 0x100 }, { 0x20, 0x30, 0x100 } };
    PVOID gt = 0;
    DWORD st = m2 ? RtlAddGrowableFunctionTable(&gt, grow, 1, 2, (ULONG_PTR)m2, (ULONG_PTR)m2 + 0x1000) : 1;
    int g1 = 0, g2a = 0, g2b = 0, gone = 0;
    if (!st && gt) {
        memcpy(m2 + 0x100, primary, sizeof primary);
        img = 0;
        g1 = RtlLookupFunctionEntry((DWORD64)m2 + 0x15, &img, 0) == &grow[0] && img == (DWORD64)m2;
        g2a = RtlLookupFunctionEntry((DWORD64)m2 + 0x25, &img, 0) == 0;
        RtlGrowFunctionTable(gt, 2);
        g2b = RtlLookupFunctionEntry((DWORD64)m2 + 0x25, &img, 0) == &grow[1];
        RtlDeleteGrowableFunctionTable(gt);
        gone = RtlLookupFunctionEntry((DWORD64)m2 + 0x15, &img, 0) == 0;
    }
    int ok2 = !st && g1 && g2a && g2b && gone;
    wsprintfA(b, "ntunwind: growable: added %lx, first %s, second %s then %s, deleted %s: %s\n", (unsigned long)st,
              g1 ? "found" : "missing", g2a ? "0" : "found", g2b ? "found" : "missing", gone ? "gone" : "kept", ok2 ? "right" : "wrong");
    say(b);
    ExitProcess(ok && ok2 ? 0 : 2);
}
