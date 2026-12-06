/* RULSW M3's test (ticket 0083): kernel32 only (ReactOS's). Exceptions
   (a fault, int3, RaiseException) caught by a vectored handler and
   continued (NtContinue); a thread (CreateThread, its wait, its exit
   code); APCs (to itself in SleepEx, and to a thread waiting alertably);
   a stack grown far (a 512 KiB array on a thread's stack); another
   thread suspended while it spins (no system calls), its context read
   and set (sent to ExitThread(77)), resumed; threads terminated while
   spinning and while waiting; a waiting thread's context read, its wait
   then ending as usual; ExitProcess with a thread still spinning. "crash":
   an access violation nobody handles: the process ends with 0xC0000005.
     x86_64-w64-mingw32-gcc -O2 -fno-tree-loop-distribute-patterns -nostdlib -e start -o ntm3.exe ntm3.c
       -lkernel32 -lgcc        (libgcc: ___chkstk_ms, the stack probe of the big array) */
#include <windows.h>

static HANDLE out;
static volatile LONG caught_av, caught_bp, caught_raise, apcs;

static void say(const char *s)
{
    DWORD n;
    WriteFile(out, s, (DWORD)lstrlenA(s), &n, 0);
}

static void say_num(const char *s, unsigned long long v)
{
    char d[24], *p = d + sizeof d;
    *--p = 0;
    *--p = '\n';
    do
        *--p = (char)('0' + v % 10);
    while (v /= 10);
    *--p = ' ';
    say(s);
    say(p);
}

static LONG CALLBACK handler(EXCEPTION_POINTERS *e)
{
    DWORD code = e->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->ExceptionInformation[1] == 0x10) {
        e->ContextRecord->Rip = e->ContextRecord->Rcx;      /* past the faulting store: its label */
        caught_av++;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == EXCEPTION_BREAKPOINT) {
        e->ContextRecord->Rip++;
        caught_bp++;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (code == 0xE0000001) {
        caught_raise++;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI worker(void *p)
{
    say("ntm3: thread runs\n");
    return 5 + (DWORD)(ULONG_PTR)p;
}

static DWORD WINAPI deep(void *p)
{
    volatile char big[512 * 1024];                 /* (far below the committed stack: it grows) */
    for (unsigned i = 0; i < sizeof big; i += 4096)
        big[i] = (char)i;
    (void)p;
    return big[4096] == 0 ? 0 : 9;
}

static volatile unsigned long long spins;
static HANDLE never;

static DWORD WINAPI spinner(void *p)
{
    (void)p;
    for (;;)
        spins++;
    return 0;                           /* (never) */
}

static void leave_thread(void)
{
    ExitThread(77);
}

static DWORD WINAPI waiter(void *p)
{
    return WaitForSingleObject((HANDLE)p, INFINITE) == WAIT_OBJECT_0 ? 90 : 91;
}

static void CALLBACK apc(ULONG_PTR v)
{
    apcs += (LONG)v;
}

static DWORD WINAPI sleeper(void *p)
{
    DWORD r = SleepEx(INFINITE, TRUE);
    (void)p;
    return r == WAIT_IO_COMPLETION ? 11 : 12;
}

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    const char *cmd = GetCommandLineA();
    int crash = 0;
    for (const char *s = cmd; *s; s++)
        if (s[0] == 'c' && s[1] == 'r' && s[2] == 'a' && s[3] == 's' && s[4] == 'h')
            crash = 1;
    if (crash) {
        say("ntm3: crashing\n");
        __asm__ volatile("movl $1, (%%rax)" : : "a"(0x20ull) : "memory");
        say("ntm3: still here?\n");
        ExitProcess(1);
    }
    AddVectoredExceptionHandler(1, handler);
    /* a fault, continued past */
    register unsigned long long keep __asm__("rbx") = 0x1234567890ull;
    __asm__ volatile("lea 1f(%%rip), %%rcx\n\tmovl $1, (%%rax)\n1:" : "+r"(keep) : "a"(0x10ull) : "rcx", "memory");
    if (caught_av == 1 && keep == 0x1234567890ull)
        say("ntm3: access violation caught, registers kept\n");
    __asm__ volatile("int3");
    if (caught_bp == 1)
        say("ntm3: breakpoint caught\n");
    RaiseException(0xE0000001, 0, 0, 0);
    if (caught_raise == 1)
        say("ntm3: RaiseException caught\n");
    /* a thread */
    DWORD tid, code = 0;
    HANDLE h = CreateThread(0, 0, worker, (void *)5, 0, &tid);
    if (h && WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0 && GetExitCodeThread(h, &code))
        say_num("ntm3: thread exit", code);
    CloseHandle(h);
    h = CreateThread(0, 0, deep, 0, 0, &tid);
    if (h && WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0 && GetExitCodeThread(h, &code))
        say_num("ntm3: deep stack thread exit", code);
    CloseHandle(h);
    /* APCs */
    QueueUserAPC(apc, GetCurrentThread(), 7);
    if (SleepEx(0, TRUE) == WAIT_IO_COMPLETION && apcs == 7)
        say("ntm3: apc to itself ran\n");
    h = CreateThread(0, 0, sleeper, 0, 0, &tid);
    Sleep(50);
    QueueUserAPC(apc, h, 3);
    if (h && WaitForSingleObject(h, INFINITE) == WAIT_OBJECT_0 && GetExitCodeThread(h, &code))
        say_num("ntm3: alertable sleeper exit", code);
    if (apcs == 10)
        say("ntm3: apc to a sleeping thread ran\n");
    /* another thread: suspended, its context read and set, resumed */
    h = CreateThread(0, 0, spinner, 0, 0, &tid);
    Sleep(30);
    SuspendThread(h);
    Sleep(50);                          /* (it stops at the next tick at the latest) */
    unsigned long long s1 = spins;
    Sleep(50);
    CONTEXT ctx;
    ctx.ContextFlags = CONTEXT_FULL;
    if (s1 && spins == s1)
        say("ntm3: suspended thread stays still\n");
    if (GetThreadContext(h, &ctx) && ctx.Rip >= (DWORD64)spinner && ctx.Rip < (DWORD64)spinner + 0x40)
        say("ntm3: its context read (rip in its loop)\n");
    ctx.Rip = (DWORD64)leave_thread;
    ctx.Rsp = (ctx.Rsp & ~15ull) - 0x88;
    ctx.ContextFlags = CONTEXT_CONTROL;
    if (SetThreadContext(h, &ctx) && ResumeThread(h) == 1 && WaitForSingleObject(h, 5000) == WAIT_OBJECT_0 &&
        GetExitCodeThread(h, &code))
        say_num("ntm3: context set, resumed, exit", code);
    CloseHandle(h);
    /* terminated: while spinning, while waiting */
    h = CreateThread(0, 0, spinner, 0, 0, &tid);
    Sleep(20);
    if (TerminateThread(h, 88) && WaitForSingleObject(h, 5000) == WAIT_OBJECT_0 && GetExitCodeThread(h, &code))
        say_num("ntm3: spinning thread terminated, exit", code);
    CloseHandle(h);
    never = CreateEventA(0, TRUE, FALSE, 0);
    h = CreateThread(0, 0, waiter, never, 0, &tid);
    Sleep(20);
    if (TerminateThread(h, 89) && WaitForSingleObject(h, 5000) == WAIT_OBJECT_0 && GetExitCodeThread(h, &code))
        say_num("ntm3: waiting thread terminated, exit", code);
    CloseHandle(h);
    /* a waiting thread's context, then its wait ends as usual */
    HANDLE ev = CreateEventA(0, TRUE, FALSE, 0);
    h = CreateThread(0, 0, waiter, ev, 0, &tid);
    Sleep(20);
    ctx.ContextFlags = CONTEXT_FULL;
    if (GetThreadContext(h, &ctx) && ctx.Rip)
        say("ntm3: waiting thread's context read\n");
    SetEvent(ev);
    if (WaitForSingleObject(h, 5000) == WAIT_OBJECT_0 && GetExitCodeThread(h, &code))
        say_num("ntm3: its wait ended, exit", code);
    CloseHandle(h);
    CreateThread(0, 0, spinner, 0, 0, &tid);   /* (still spinning at ExitProcess) */
    Sleep(10);
    say("ntm3: done\n");
    ExitProcess(0);
}
