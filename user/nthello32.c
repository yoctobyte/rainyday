/* A 32-bit Windows program (i386 PE32), 0200's M1: through WoW64 (Wine's wow64.dll and wow64cpu.dll, ReactOS's i386
   ntdll and kernel32 in C:\ReactOS\syswow64) it writes a line, then starts a thread (its own TEB32 and fs: NOT's
   NtWow64Call) that writes another and ends with 42, and ends with 5. No C runtime: kernel32 only.
   Built by clang-cl and lld-link (tools/rulswtest.sh), kernel32's import library by llvm-dlltool */
typedef void *HANDLE;
typedef unsigned long DWORD;
__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) HANDLE __stdcall CreateThread(void *, DWORD, DWORD (__stdcall *)(void *), void *, DWORD, DWORD *);
__declspec(dllimport) DWORD __stdcall WaitForSingleObject(HANDLE, DWORD);
__declspec(dllimport) int __stdcall GetExitCodeThread(HANDLE, DWORD *);
__declspec(dllimport) void __stdcall RaiseException(DWORD, DWORD, DWORD, const unsigned *);
__declspec(dllimport) void __stdcall RtlUnwind(void *, void *, void *, void *);
__declspec(dllimport) void *__stdcall VirtualAlloc(void *, DWORD, DWORD, DWORD);
__declspec(dllimport) HANDLE __stdcall LoadLibraryA(const char *);
__declspec(dllimport) void *__stdcall GetProcAddress(HANDLE, const char *);
__declspec(dllimport) DWORD __stdcall GetLogicalDrives(void);

static void say_n(const char *m, DWORD l)
{
    DWORD n = 0;
    WriteFile(GetStdHandle((DWORD)-11), m, l, &n, 0);
}
#define say(m) say_n(m, sizeof m - 1)   /* (no strlen: no C runtime) */

int _fltused;                           /* (doubles, no C runtime: the symbol MSVC's code expects) */
static void say_hex(const char *what, unsigned l, unsigned v)   /* ("nthello32: WHAT 0x..." with no C runtime) */
{
    volatile char b[80];                /* (volatile: no memcpy made of the copies) */
    unsigned n = 0;
    for (const char *p = "nthello32: "; *p; p++)
        b[n++] = *p;
    for (unsigned i = 0; i < l && n < 60; i++)
        b[n++] = what[i];
    b[n++] = ' ', b[n++] = '0', b[n++] = 'x';
    for (int sh = 28; sh >= 0; sh -= 4)
        b[n++] = "0123456789abcdef"[(v >> sh) & 15];
    b[n++] = '\n';
    say_n((const char *)b, n);
}
#define say_x(w, v) say_hex(w, sizeof w - 1, v)

/* the x87 state a 32-bit thread starts with, and ucrtbase's log(4.0) both ways: its x87 log (cdecl, st0) and its
   _libm_sse2_log_precise (xmm0 in, xmm0 out, as MSVC's /arch:SSE2 code calls it): CPython 32-bit's import random
   stopped at "math domain error" (0200; information) */
/* UTF-16 to ANSI and back in a 32-bit process (ntwin's GetWindowTextA gave "????????c" for "Ansi title", 0200):
   kernel32's WideCharToMultiByte and MultiByteToWideChar, ntdll's RtlUnicodeToMultiByteN, the ANSI code page */
static void nls_probe(void)
{
    typedef unsigned short wchar;
    HANDLE k = LoadLibraryA("kernel32.dll"), n = LoadLibraryA("ntdll.dll");
    int (__stdcall *w2m)(unsigned, DWORD, const wchar *, int, char *, int, const char *, int *) = GetProcAddress(k, "WideCharToMultiByte");
    int (__stdcall *m2w)(unsigned, DWORD, const char *, int, wchar *, int) = GetProcAddress(k, "MultiByteToWideChar");
    unsigned (__stdcall *acp)(void) = GetProcAddress(k, "GetACP");
    long (__stdcall *rtl)(char *, DWORD, DWORD *, const wchar *, DWORD) = GetProcAddress(n, "RtlUnicodeToMultiByteN");
    static const wchar ansi[] = { 'A', 'n', 's', 'i', 0 };
    volatile char a[16];
    wchar w[16];
    DWORD got = 0;
    if (acp)
        say_x("ACP", acp());
    for (int i = 0; i < 16; i++) a[i] = 0;
    int r = w2m ? w2m(0, 0, ansi, 4, (char *)a, 16, 0, 0) : -1;
    say_x("w2m result", (unsigned)r);
    say_x("w2m bytes", (unsigned char)a[0] | (unsigned char)a[1] << 8 | (unsigned char)a[2] << 16 | (unsigned)(unsigned char)a[3] << 24);
    for (int i = 0; i < 16; i++) a[i] = 0;
    long st = rtl ? rtl((char *)a, 16, &got, ansi, 8) : -1;
    say_x("rtl status", (unsigned)st);
    say_x("rtl bytes", (unsigned char)a[0] | (unsigned char)a[1] << 8 | (unsigned char)a[2] << 16 | (unsigned)(unsigned char)a[3] << 24);
    w[0] = w[1] = 0;
    r = m2w ? m2w(0, 0, "Ansi", 4, w, 16) : -1;
    say_x("m2w result", (unsigned)r);
    say_x("m2w chars", w[0] | (unsigned)w[1] << 16);
    unsigned peb;
    __asm__("movl %%fs:0x30, %0" : "=r"(peb));
    say_x("peb ansi table", *(unsigned *)(peb + 0x58));
}

static void fpu_probe(void)
{
    struct { unsigned short cw, r0, sw, r1, tag, r2; unsigned rest[4]; } env;
    __asm__ volatile("fnstenv %0" : "=m"(env));
    __asm__ volatile("fldcw %0" :: "m"(env.cw));    /* (fnstenv masks the exceptions: the control word back) */
    say_x("x87 cw", env.cw);
    say_x("x87 sw", env.sw);
    say_x("x87 tag", env.tag);
    unsigned mx;
    __asm__ volatile("stmxcsr %0" : "=m"(mx));
    say_x("mxcsr", mx);
    HANDLE u = LoadLibraryA("ucrtbase.dll");
    if (!u) {
        say("nthello32: no ucrtbase\n");
        return;
    }
    double (__cdecl *lg)(double) = (double (__cdecl *)(double))GetProcAddress(u, "log");
    void *sl = GetProcAddress(u, "_libm_sse2_log_precise");
    static volatile double four = 4.0;
    if (lg) {
        double r = lg(four);
        unsigned hi = (unsigned)(*(unsigned long long *)&r >> 32);
        if (r > 1.386 && r < 1.387)
            say_x("log ok, bits", hi);
        else
            say_x("log bad, bits", hi);
    }
    if (sl) {
        double r = 0;
        __asm__ volatile("movsd %1, %%xmm0; call *%2; movsd %%xmm0, %0"
                         : "=m"(r) : "m"(four), "r"(sl) : "eax", "ecx", "edx", "xmm0", "xmm1", "memory");
        unsigned hi = (unsigned)(*(unsigned long long *)&r >> 32);
        if (r > 1.386 && r < 1.387)
            say_x("sse2 log ok, bits", hi);
        else
            say_x("sse2 log bad, bits", hi);
    }
    {                                   /* (CPython's random: 4 * exp(-0.5) / sqrt(2.0), through math's pointers to
                                           ucrtbase's own exp and sqrt; errno around each) */
        double (__cdecl *ex)(double) = (double (__cdecl *)(double))GetProcAddress(u, "exp");
        double (__cdecl *sq)(double) = (double (__cdecl *)(double))GetProcAddress(u, "sqrt");
        int *(__cdecl *er)(void) = (int *(__cdecl *)(void))GetProcAddress(u, "_errno");
        static volatile double mhalf = -0.5, two = 2.0;
        if (ex && sq && er) {
            *er() = 0;
            double r = ex(mhalf);
            unsigned e1 = (unsigned)*er(), hi = (unsigned)(*(unsigned long long *)&r >> 32);
            if (r > 0.6065 && r < 0.6066)
                say_x("exp ok, bits", hi);
            else
                say_x("exp bad, bits", hi);
            say_x("exp errno", e1);
            *er() = 0;
            r = sq(two);
            e1 = (unsigned)*er(), hi = (unsigned)(*(unsigned long long *)&r >> 32);
            if (r > 1.4142 && r < 1.4143)
                say_x("sqrt ok, bits", hi);
            else
                say_x("sqrt bad, bits", hi);
            say_x("sqrt errno", e1);
        }
    }
    __asm__ volatile("fnstenv %0" : "=m"(env));
    __asm__ volatile("fldcw %0" :: "m"(env.cw));
    say_x("x87 tag after", env.tag);
}

static DWORD __stdcall worker(void *p)
{
    unsigned self;
    __asm__ volatile("mov %%fs:0x18, %0" : "=r"(self));     /* (its TEB32's Self: not the first thread's) */
    if (self != (unsigned)p)
        say("nthello32: thread ok\n");
    else
        say("nthello32: thread has the first thread's TEB\n");
    return 42;
}

/* 32-bit SEH: an EXCEPTION_REGISTRATION on fs:[0], RaiseException (continuable): the handler called with its
   record, its own frame, the code and argument; ExceptionContinueExecution, RaiseException returns */
struct reg { struct reg *next; void *handler; unsigned seen; };
typedef struct { DWORD code, flags; void *rec, *addr; DWORD n; unsigned info[15]; } EXREC;

static unsigned good = 0x5150;

static int __cdecl handler(EXREC *r, struct reg *frame, void *ctx, void *dc)
{
    (void)dc;
    if (r->code == 0xE0000032u && r->n == 1 && r->info[0] == 0x1234 && !(r->flags & 6))
        frame->seen = 1;
    if (r->code == 0xC0000005u && r->n == 2 && r->info[0] == 0 && r->info[1] == 0) {
        *(unsigned *)((char *)ctx + 0xA0) = (unsigned)&good;   /* (CONTEXT's Esi: the read retried there) */
        frame->seen = 2;
    }
    return 0;                           /* ExceptionContinueExecution */
}

/* an unwind, as Delphi's except blocks do: the handler unwinds to its own frame (RtlUnwind: the frames above it told,
   ZwContinue back), then leaves for the except block (here a longjmp) */
static void *jb[5];

static int __cdecl uhandler(EXREC *r, struct reg *frame, void *ctx, void *dc)
{
    (void)ctx, (void)dc;
    if (r->flags & 6)
        return 1;                       /* (unwinding: ExceptionContinueSearch) */
    if (r->code != 0xE0000033u)
        return 1;
    frame->seen = 3;
    RtlUnwind(frame, 0, r, 0);
    frame->seen = 4;
    __builtin_longjmp(jb, 1);
}

void start(void)
{
    unsigned esp, self;
    __asm__ volatile("mov %%esp, %0" : "=r"(esp));
    __asm__ volatile("mov %%fs:0x18, %0" : "=r"(self));
    say("nthello32: hello from 32-bit\n");
    DWORD code = 0;
    HANDLE t = CreateThread(0, 0, worker, (void *)self, 0, 0);
    if (!t)
        say("nthello32: CreateThread failed\n");
    else if (WaitForSingleObject(t, 10000) || !GetExitCodeThread(t, &code) || code != 42)
        say("nthello32: the thread did not end with 42\n");
    {
        struct reg rg = { 0, (void *)handler, 0 };
        unsigned arg = 0x1234;
        __asm__ volatile("mov %%fs:0, %%eax; mov %%eax, (%0); mov %0, %%fs:0" :: "r"(&rg) : "eax", "memory");
        RaiseException(0xE0000032u, 0, 1, &arg);
        __asm__ volatile("mov (%0), %%eax; mov %%eax, %%fs:0" :: "r"(&rg) : "eax", "memory");
        if (rg.seen)
            say("nthello32: seh ok\n");
    }
    {                                   /* (a fault in 32-bit code: a read of 0, the handler points Esi elsewhere) */
        struct reg rg = { 0, (void *)handler, 0 };
        unsigned v = 0;
        __asm__ volatile("mov %%fs:0, %%eax; mov %%eax, (%0); mov %0, %%fs:0" :: "r"(&rg) : "eax", "memory");
        __asm__ volatile("xor %%esi, %%esi; mov (%%esi), %0" : "=r"(v) :: "esi", "memory");
        __asm__ volatile("mov (%0), %%eax; mov %%eax, %%fs:0" :: "r"(&rg) : "eax", "memory");
        if (rg.seen == 2 && v == 0x5150)
            say("nthello32: fault seh ok\n");
    }
    {   /* (a reservation bigger than Linux's MAP_32BIT range, 1..2 GiB: NOT finds it room below 4 GiB) */
        void *big = VirtualAlloc(0, 0x50000000, 0x2000 /* MEM_RESERVE */, 1 /* PAGE_NOACCESS */);
        if (big)
            say("nthello32: big reserve ok\n");
        else
            say("nthello32: big reserve failed\n");
    }
    if (GetLogicalDrives() & 1u << 2)   /* (C:: ProcessDeviceMap, which Wine's wow64 leaves out: notext's, 0226) */
        say("nthello32: drives ok\n");
    {
        static struct reg *volatile urg;
        struct reg rg = { 0, (void *)uhandler, 0 };
        urg = &rg;
        if (!__builtin_setjmp(jb)) {
            __asm__ volatile("mov %%fs:0, %%eax; mov %%eax, (%0); mov %0, %%fs:0" :: "r"(&rg) : "eax", "memory");
            RaiseException(0xE0000033u, 1 /* EXCEPTION_NONCONTINUABLE */, 0, 0);
            say("nthello32: RaiseException returned\n");
        }
        __asm__ volatile("mov (%0), %%eax; mov %%eax, %%fs:0" :: "r"(urg) : "eax", "memory");
        if (urg->seen == 4)
            say("nthello32: unwind seh ok\n");
        else
            say("nthello32: unwind seh failed\n");
    }
    fpu_probe();
    nls_probe();
    ExitProcess(esp >> 31 ? 2 : 5);    /* (a 32-bit stack, below 2 GiB) */
}
