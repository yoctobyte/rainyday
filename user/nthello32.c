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

static void say_n(const char *m, DWORD l)
{
    DWORD n = 0;
    WriteFile(GetStdHandle((DWORD)-11), m, l, &n, 0);
}
#define say(m) say_n(m, sizeof m - 1)   /* (no strlen: no C runtime) */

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
    ExitProcess(esp >> 31 ? 2 : 5);    /* (a 32-bit stack, below 2 GiB) */
}
