/* RULSW M3's test (ticket 0083): kernel32 only (ReactOS's). Exceptions
   (a fault, int3, RaiseException) caught by a vectored handler and
   continued (NtContinue); a thread (CreateThread, its wait, its exit
   code); APCs (to itself in SleepEx, and to a thread waiting alertably);
   a stack grown far (a 512 KiB array on a thread's stack); another
   thread suspended while it spins (no system calls), its context read
   and set (sent to ExitThread(77)), resumed; threads terminated while
   spinning and while waiting; a waiting thread's context read, its wait
   then ending as usual; the waitable objects: a named mutex (recursive,
   opened by name, blocking another thread, abandoned when its owner
   exits), a semaphore (its count, its limit), a periodic waitable timer
   and its APC, a manual one waited on, wait-all, SignalObjectAndWait,
   PulseEvent, a duplicated handle, a named event opened; the time page
   moving (GetTickCount, GetSystemTimeAsFileTime), and the time-stamp
   counter's mapping NOT publishes there (kusd_clock.h) agreeing with
   QueryPerformanceCounter, never back, finer than 1 ms; ExitProcess with a
   thread still spinning. "crash":
   an access violation nobody handles: the process ends with 0xC0000005.
     x86_64-w64-mingw32-gcc -O2 -fno-tree-loop-distribute-patterns -nostdlib -e start -o ntm3.exe ntm3.c
       -lkernel32 -ladvapi32 -lgcc   (libgcc: ___chkstk_ms, the stack probe of the big array) */
#include <windows.h>
#include <winternl.h>
#include "../not/kusd_clock.h"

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

/* LockFileEx that waits (exclusive, no FAIL_IMMEDIATELY) on the handle given: 1 when granted */
static DWORD WINAPI lock_waiter(void *p)
{
    OVERLAPPED o = { 0 };
    o.Offset = 10;
    return LockFileEx((HANDLE)p, LOCKFILE_EXCLUSIVE_LOCK, 0, 5, 0, &o);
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

static HANDLE mtx;
static volatile LONG timer_apcs;

static DWORD WINAPI mutex_try(void *p)
{
    (void)p;
    return WaitForSingleObject(mtx, 50) == WAIT_TIMEOUT ? 60 : 61;
}

static DWORD WINAPI mutex_keep(void *p)
{
    (void)p;
    return WaitForSingleObject(mtx, INFINITE) == WAIT_OBJECT_0 ? 62 : 63;   /* (and exits owning it) */
}

static DWORD WINAPI wait_then_set(void *p)
{
    HANDLE *e = p;
    if (WaitForSingleObject(e[0], 5000) != WAIT_OBJECT_0)
        return 1;
    SetEvent(e[1]);
    return 0;
}

static void CALLBACK timer_apc(void *ctx, DWORD lo, DWORD hi)
{
    (void)ctx; (void)lo; (void)hi;
    InterlockedIncrement(&timer_apcs);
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
    /* a named mutex */
    mtx = CreateMutexA(0, TRUE, "ntm3 mutex");
    if (mtx && WaitForSingleObject(mtx, 0) == WAIT_OBJECT_0)
        say("ntm3: mutex taken again by its owner\n");
    HANDLE m2 = CreateMutexA(0, FALSE, "ntm3 mutex");
    DWORD le = GetLastError();
    if (m2 && le == ERROR_ALREADY_EXISTS)
        say("ntm3: mutex made again: already exists\n");
    else
        say_num("ntm3: mutex made again: last error", le);
    HANDLE m3 = OpenMutexA(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, "ntm3 mutex");
    h = CreateThread(0, 0, mutex_try, 0, 0, &tid);
    if (WaitForSingleObject(h, 5000) == WAIT_OBJECT_0 && GetExitCodeThread(h, &code))
        say_num("ntm3: another thread cannot have it, exit", code);
    CloseHandle(h);
    if (ReleaseMutex(m3) && ReleaseMutex(mtx) && !ReleaseMutex(mtx) && GetLastError() == ERROR_NOT_OWNER)
        say("ntm3: mutex released twice, a third time not owned\n");
    h = CreateThread(0, 0, mutex_keep, 0, 0, &tid);
    WaitForSingleObject(h, 5000);
    if (GetExitCodeThread(h, &code) && code == 62 && WaitForSingleObject(m2, 1000) == WAIT_ABANDONED)
        say("ntm3: its owner exited: abandoned\n");
    ReleaseMutex(m2);
    CloseHandle(h);
    CloseHandle(m2);
    CloseHandle(m3);
    /* a semaphore */
    HANDLE sem = CreateSemaphoreA(0, 2, 3, 0);
    LONG prev = -1;
    if (WaitForSingleObject(sem, 0) == WAIT_OBJECT_0 && WaitForSingleObject(sem, 0) == WAIT_OBJECT_0 &&
        WaitForSingleObject(sem, 0) == WAIT_TIMEOUT && ReleaseSemaphore(sem, 2, &prev) && prev == 0 &&
        !ReleaseSemaphore(sem, 2, 0))
        say("ntm3: semaphore counts, its limit kept\n");
    /* wait-all: the mutex (free) and the semaphore (2): both taken */
    HANDLE two[2] = { mtx, sem };
    if (WaitForMultipleObjects(2, two, TRUE, 1000) == WAIT_OBJECT_0 && ReleaseMutex(mtx) &&
        ReleaseSemaphore(sem, 1, &prev) && prev == 1)
        say("ntm3: wait-all took both\n");
    /* timers: periodic with an APC, and a manual one */
    HANDLE tm = CreateWaitableTimerA(0, FALSE, 0);
    LARGE_INTEGER due;
    due.QuadPart = -500000;             /* 50 ms */
    if (SetWaitableTimer(tm, &due, 20, timer_apc, 0, FALSE)) {
        for (int i = 0; i < 50 && timer_apcs < 3; i++)
            SleepEx(100, TRUE);
        CancelWaitableTimer(tm);
        if (timer_apcs >= 3)
            say("ntm3: periodic timer's APCs ran\n");
    }
    HANDLE tm2 = CreateWaitableTimerA(0, TRUE, 0);
    due.QuadPart = -300000;
    if (SetWaitableTimer(tm2, &due, 0, 0, 0, FALSE) && WaitForSingleObject(tm2, 0) == WAIT_TIMEOUT &&
        WaitForSingleObject(tm2, 2000) == WAIT_OBJECT_0 && WaitForSingleObject(tm2, 0) == WAIT_OBJECT_0)
        say("ntm3: timer signaled when due, stays so\n");
    /* SignalObjectAndWait; PulseEvent; a duplicate; a named event opened */
    HANDLE ev2[2] = { CreateEventA(0, FALSE, FALSE, 0), CreateEventA(0, FALSE, FALSE, 0) };
    h = CreateThread(0, 0, wait_then_set, ev2, 0, &tid);
    if (SignalObjectAndWait(ev2[0], ev2[1], 5000, FALSE) == WAIT_OBJECT_0)
        say("ntm3: signal and wait answered\n");
    WaitForSingleObject(h, 5000);
    CloseHandle(h);
    HANDLE pe = CreateEventA(0, TRUE, FALSE, 0);
    h = CreateThread(0, 0, waiter, pe, 0, &tid);
    Sleep(30);
    PulseEvent(pe);
    if (WaitForSingleObject(h, 5000) == WAIT_OBJECT_0 && GetExitCodeThread(h, &code) && code == 90 &&
        WaitForSingleObject(pe, 0) == WAIT_TIMEOUT)
        say("ntm3: pulse released the waiter, left it reset\n");
    CloseHandle(h);
    HANDLE dup = 0;
    if (DuplicateHandle(GetCurrentProcess(), pe, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS) &&
        SetEvent(dup) && CloseHandle(dup) && WaitForSingleObject(pe, 0) == WAIT_OBJECT_0)
        say("ntm3: duplicated handle, same event\n");
    {   /* a handle's low two bits: the caller's tags, ignored (ATL's registrar closes keys so) */
        HANDLE te = CreateEventA(0, TRUE, FALSE, 0);
        if (te && SetEvent((HANDLE)((ULONG_PTR)te | 1)) && WaitForSingleObject(te, 0) == WAIT_OBJECT_0 &&
            CloseHandle((HANDLE)((ULONG_PTR)te | 2)) && WaitForSingleObject(te, 0) == WAIT_FAILED)
            say("ntm3: tagged handle bits ignored\n");
    }
    HANDLE ne = CreateEventA(0, TRUE, FALSE, "ntm3 event"), no = OpenEventA(EVENT_ALL_ACCESS, FALSE, "ntm3 event");
    if (ne && no && SetEvent(no) && WaitForSingleObject(ne, 0) == WAIT_OBJECT_0 &&
        !OpenEventA(EVENT_ALL_ACCESS, FALSE, "ntm3 none") && GetLastError() == ERROR_FILE_NOT_FOUND)
        say("ntm3: named event opened by name\n");
    /* the time page moves */
    DWORD t0 = GetTickCount();
    FILETIME f0, f1;
    GetSystemTimeAsFileTime(&f0);
    Sleep(200);
    DWORD dt = GetTickCount() - t0;
    GetSystemTimeAsFileTime(&f1);
    ULONGLONG df = (((ULONGLONG)f1.dwHighDateTime << 32 | f1.dwLowDateTime) -
                    ((ULONGLONG)f0.dwHighDateTime << 32 | f0.dwLowDateTime)) / 10000;
    if (dt >= 150 && dt < 1000 && df >= 150 && df < 1000)
        say("ntm3: tick count and system time move\n");
    else {
        say_num("ntm3: ticks moved (ms)", dt);
        say_num("ntm3: system time moved (ms)", df);
    }
    /* the system time's steps: the page's ticks (ReactOS as it is), or
       finer (Rainyday's patched kernel32: the counter's time) */
    ULONGLONG step = ~0ull;
    for (int i = 0; i < 5; i++) {
        FILETIME a, b;
        GetSystemTimeAsFileTime(&a);
        do
            GetSystemTimeAsFileTime(&b);
        while (b.dwLowDateTime == a.dwLowDateTime && b.dwHighDateTime == a.dwHighDateTime);
        ULONGLONG d = (((ULONGLONG)b.dwHighDateTime << 32 | b.dwLowDateTime) -
                       ((ULONGLONG)a.dwHighDateTime << 32 | a.dwLowDateTime));
        if (d < step)
            step = d;
    }
    say(step < 10000 ? "ntm3: system time in steps under 1 ms\n" : "ntm3: system time in ticks\n");
    /* the counter's mapping: valid (NOT publishes it a second after its start) */
    const volatile unsigned char *kusd = (const volatile unsigned char *)0x7FFE0000;
    uint64_t c0, c1, prevns = 0;
    LARGE_INTEGER q0, q1;
    int agree = 0, back = 0, fine = 0;
    LONGLONG worst = 0;                         /* (the farthest outside the window, 100 ns units: for the log) */
    for (int i = 0; i < 30 && !kusd_clock_read(kusd, &c0, 0); i++)
        Sleep(100);
    for (int i = 0; i < 200; i++) {
        QueryPerformanceCounter(&q0);           /* (an NT call: CLOCK_MONOTONIC in 100 ns) */
        kusd_clock_read(kusd, &c0, 0);
        QueryPerformanceCounter(&q1);
        if ((LONGLONG)(c0 / 100) >= q0.QuadPart - 500 && (LONGLONG)(c0 / 100) <= q1.QuadPart + 500)
            agree++;                            /* (within 50 us of the call's window) */
        else {
            LONGLONG v = (LONGLONG)(c0 / 100), off = v < q0.QuadPart ? v - q0.QuadPart : v - q1.QuadPart;
            if ((off < 0 ? -off : off) > (worst < 0 ? -worst : worst))
                worst = off;
        }
        if (c0 < prevns)
            back++;
        if (prevns && c0 - prevns < 1000000 && c0 != prevns)
            fine++;
        prevns = c0;
    }
    if (agree == 200 && !back && fine > 100)
        say("ntm3: counter mapping agrees with the clock, finer than 1 ms\n");
    else {
        say_num("ntm3: counter mapping: agreeing", agree);
        say_num("ntm3: counter mapping: back", back);
        say_num("ntm3: counter mapping: fine", fine);
        say_num(worst < 0 ? "ntm3: counter mapping: worst behind the clock by (us)"
                          : "ntm3: counter mapping: worst ahead of the clock by (us)",
                (unsigned long long)((worst < 0 ? -worst : worst) / 10));
    }
    kusd_clock_read(kusd, &c0, 0);
    Sleep(1500);                                /* (across a re-anchoring) */
    kusd_clock_read(kusd, &c1, 0);
    if (c1 - c0 >= 1400000000ull && c1 - c0 < 2500000000ull)
        say("ntm3: counter mapping moves with the clock\n");
    else
        say_num("ntm3: counter mapping moved (us)", (c1 - c0) / 1000);
    {   /* a file's security: its owner the token's user (NtQuerySecurityObject; Git's "dubious ownership" check) */
        static BYTE sd[512], tu[128];
        DWORD need = 0, tl = 0;
        PSID owner = 0;
        BOOL def = 0, dacl = 0, dd = 0;
        PACL acl = 0;
        HANDLE tok = 0;
        BOOL ok = GetFileSecurityW(L"C:\\", OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION |
                                   DACL_SECURITY_INFORMATION, sd, sizeof sd, &need) &&
                  GetSecurityDescriptorOwner(sd, &owner, &def) && owner &&
                  GetSecurityDescriptorDacl(sd, &dacl, &acl, &dd) && dacl &&
                  OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok) &&
                  GetTokenInformation(tok, TokenUser, tu, sizeof tu, &tl) && EqualSid(owner, ((TOKEN_USER *)tu)->User.Sid);
        say(ok ? "ntm3: a file's owner is the token's user\n" : "ntm3: a file's owner is not the token's user\n");
    }
    {   /* its own times (ProcessTimes: FFmpeg's) and the clock's adjustment (SystemTimeAdjustmentInformation) */
        FILETIME cr, ex, k, u, now;
        DWORD adj = 0, inc = 0;
        BOOL off = 0;
        GetSystemTimeAsFileTime(&now);
        BOOL ok = GetProcessTimes(GetCurrentProcess(), &cr, &ex, &k, &u) &&
                  CompareFileTime(&cr, &now) <= 0 && (cr.dwHighDateTime || cr.dwLowDateTime) &&
                  GetSystemTimeAdjustment(&adj, &inc, &off) && inc;
        say(ok ? "ntm3: process times and the clock's adjustment\n" : "ntm3: process times or the clock's adjustment wrong\n");
    }
    /* drives and volumes: ProcessDeviceMap, FileFsAttributeInformation; no job */
    DWORD drives = GetLogicalDrives();
    WCHAR fsname[16] = { 0 };
    DWORD serial, maxlen, fsflags;
    BOOL vol = GetVolumeInformationW(L"C:\\", 0, 0, &serial, &maxlen, &fsflags, fsname, 16);
    BOOL injob = TRUE, ij = IsProcessInJob(GetCurrentProcess(), 0, &injob);
    if (drives == (1u << 2 | 1u << 25) && GetDriveTypeW(L"C:\\") == DRIVE_FIXED && vol && !lstrcmpW(fsname, L"NTFS") &&
        maxlen == 255 && ij && !injob)
        say("ntm3: drives C: and Z:, an NTFS volume, no job\n");
    else {
        say_num("ntm3: drives", drives);
        say_num("ntm3: drive type", GetDriveTypeW(L"C:\\"));
        say_num("ntm3: volume", (unsigned long long)vol * 1000 + maxlen);
        say_num("ntm3: job", (unsigned long long)ij * 10 + (unsigned long long)injob);
    }
    /* the system's numbers: memory (SystemPerformanceInformation), CPU times (processors'), the process list */
    MEMORYSTATUSEX ms = { sizeof ms };
    BOOL gms = GlobalMemoryStatusEx(&ms);
    FILETIME fi, fk, fu;
    BOOL gst = GetSystemTimes(&fi, &fk, &fu);
    typedef LONG (WINAPI *qsi_t)(ULONG, PVOID, ULONG, PULONG);
    qsi_t qsi = (qsi_t)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQuerySystemInformation");
    static BYTE pl[0x20000];
    ULONG got = 0;
    LONG qs = qsi ? qsi(5, pl, sizeof pl, &got) : -1;
    int me = 0, procs = 0;
    for (BYTE *p = pl; qs == 0; p += *(ULONG *)p) {
        procs++;
        UNICODE_STRING *nm = (UNICODE_STRING *)(p + 0x38);
        if (*(ULONG_PTR *)(p + 0x50) == GetCurrentProcessId() && *(ULONG *)(p + 4) >= 1 && nm->Buffer &&
            !lstrcmpiW(nm->Buffer, L"ntm3.exe"))
            me = 1;
        if (!*(ULONG *)p)
            break;
    }
    /* a file's mapping outlives the file's handle (user32 reads icons out of DLLs so) */
    {
        WCHAR self[MAX_PATH];
        GetModuleFileNameW(0, self, MAX_PATH);
        HANDLE fh = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
        HANDLE mh = fh != INVALID_HANDLE_VALUE ? CreateFileMappingW(fh, 0, PAGE_READONLY, 0, 0, 0) : 0;
        CloseHandle(fh);
        const BYTE *v = mh ? MapViewOfFile(mh, FILE_MAP_READ, 0, 0, 0) : 0;
        CloseHandle(mh);
        if (v && v[0] == 'M' && v[1] == 'Z')
            say("ntm3: a file's view after its handles closed\n");
        /* NtAreMappedFilesTheSame: two views of this file the same; a pagefile view not */
        LONG (WINAPI *same)(PVOID, PVOID) =
            (LONG (WINAPI *)(PVOID, PVOID))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtAreMappedFilesTheSame");
        HANDLE fh2 = CreateFileW(self, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
        HANDLE mh2 = fh2 != INVALID_HANDLE_VALUE ? CreateFileMappingW(fh2, 0, PAGE_READONLY, 0, 0, 0) : 0;
        const BYTE *v2 = mh2 ? MapViewOfFile(mh2, FILE_MAP_READ, 0, 0, 0) : 0;
        HANDLE pg = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 4096, 0);
        const BYTE *pv = pg ? MapViewOfFile(pg, FILE_MAP_READ, 0, 0, 0) : 0;
        {   /* GetFileInformationByHandle: a file's index the same through two handles, another file's not (0100:
               Python's os.stat) */
            BY_HANDLE_FILE_INFORMATION i1 = { 0 }, i2 = { 0 }, i3 = { 0 };
            WCHAR k32[MAX_PATH];
            GetSystemDirectoryW(k32, MAX_PATH);
            lstrcatW(k32, L"\\kernel32.dll");
            HANDLE fh3 = CreateFileW(k32, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
            if (GetFileInformationByHandle(fh2, &i1) && GetFileInformationByHandle(fh2, &i2) &&
                fh3 != INVALID_HANDLE_VALUE && GetFileInformationByHandle(fh3, &i3) &&
                i1.nFileIndexLow == i2.nFileIndexLow && i1.nFileIndexHigh == i2.nFileIndexHigh &&
                (i1.nFileIndexLow != i3.nFileIndexLow || i1.nFileIndexHigh != i3.nFileIndexHigh) && i1.nFileSizeLow > 0)
                say("ntm3: file information by handle, its index\n");
            if (fh3 != INVALID_HANDLE_VALUE)
                CloseHandle(fh3);
        }
        if (same && v && v2 && pv) {
            LONG s1 = same((PVOID)v, (PVOID)(v2 + 16)), s2 = same((PVOID)v, (PVOID)pv);
            if (s1 == 0 && s2 == (LONG)0xC00000D4)
                say("ntm3: mapped files the same, or not\n");
            else
                say_num("ntm3: mapped files the same", (unsigned long long)(ULONG)s1 << 32 | (ULONG)s2);
        }
        if (pv)
            UnmapViewOfFile(pv);
        if (v2)
            UnmapViewOfFile(v2);
        CloseHandle(pg);
        CloseHandle(mh2);
        CloseHandle(fh2);
        if (v)
            UnmapViewOfFile(v);
    }
    {   /* GetTempFileName with no number given: basesrv's unique ids (CSR), each a new file */
        WCHAR d[MAX_PATH], t1[MAX_PATH], t2[MAX_PATH];
        GetTempPathW(MAX_PATH, d);
        UINT u1 = GetTempFileNameW(d, L"nt", 0, t1), u2 = GetTempFileNameW(d, L"nt", 0, t2);
        if (u1 && u2 && u1 != u2 && GetFileAttributesW(t1) != INVALID_FILE_ATTRIBUTES && GetFileAttributesW(t2) != INVALID_FILE_ATTRIBUTES)
            say("ntm3: temp file names unique\n");
        else
            say_num("ntm3: temp file ids", (unsigned long long)u1 << 16 | u2);
        /* byte-range locks between two handles of one file */
        HANDLE a = CreateFileW(t1, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
        HANDLE b = CreateFileW(t1, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
        BOOL l1 = LockFile(a, 0, 0, 100, 0), l2 = LockFile(b, 50, 0, 10, 0), l3 = LockFile(b, 200, 0, 10, 0);
        BOOL k1 = UnlockFile(a, 0, 0, 100, 0), l4 = LockFile(b, 50, 0, 10, 0), k2 = UnlockFile(a, 0, 0, 100, 0);
        /* a lock that waits: granted once the range is let go (a thread's, then an overlapped one's event) */
        BOOL m1 = LockFile(a, 0, 0, 40, 0);       /* (b holds 50..59 still) */
        HANDLE lt = CreateThread(0, 0, lock_waiter, b, 0, 0);
        DWORD early = WaitForSingleObject(lt, 300), got = 0;
        BOOL m2 = UnlockFile(a, 0, 0, 40, 0);
        DWORD late = WaitForSingleObject(lt, 5000);
        GetExitCodeThread(lt, &got);
        CloseHandle(lt);
        OVERLAPPED ov = { 0 };
        ov.hEvent = CreateEventW(0, TRUE, FALSE, 0);
        ov.Offset = 10;
        BOOL m3 = LockFileEx(a, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &ov);      /* (b holds 10..14: waits) */
        DWORD pend = GetLastError(), e1 = WaitForSingleObject(ov.hEvent, 200);
        BOOL m4 = UnlockFile(b, 10, 0, 5, 0);
        DWORD e2 = WaitForSingleObject(ov.hEvent, 5000), ovn = 0;
        BOOL m5 = GetOverlappedResult(a, &ov, &ovn, FALSE), m6 = UnlockFile(a, 10, 0, 1, 0);
        CloseHandle(ov.hEvent);
        if (m1 && early == WAIT_TIMEOUT && m2 && late == WAIT_OBJECT_0 && got == 1 && !m3 && pend == ERROR_IO_PENDING &&
            e1 == WAIT_TIMEOUT && m4 && e2 == WAIT_OBJECT_0 && m5 && m6)
            say("ntm3: a lock waits till the range is let go\n");
        else
            say_num("ntm3: waiting locks", (unsigned long long)m1 << 40 | (unsigned long long)early << 28 | m2 << 27 |
                    late << 20 | got << 19 | m3 << 18 | (pend & 0x3FF) << 8 | (e1 != 0) << 7 | m4 << 6 | (e2 != 0) << 5 |
                    m5 << 4 | m6 << 3);
        CloseHandle(b);                 /* (its locks go with it) */
        BOOL l5 = LockFile(a, 55, 0, 1, 0);
        CloseHandle(a);
        if (l1 && !l2 && l3 && k1 && l4 && !k2 && l5)
            say("ntm3: byte-range locks right\n");
        else
            say_num("ntm3: locks", (unsigned long long)l1 << 6 | l2 << 5 | l3 << 4 | k1 << 3 | l4 << 2 | k2 << 1 | l5);
        {   /* DuplicateHandle: a file's (the original closed, the copy writes on), a file section's, a pagefile one's */
            HANDLE p = GetCurrentProcess(), f = CreateFileW(t2, GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0), f2 = 0;
            DWORD wr = 0, rd = 0;
            char buf[8] = "";
            BOOL d1 = DuplicateHandle(p, f, p, &f2, 0, FALSE, DUPLICATE_SAME_ACCESS);
            CloseHandle(f);
            BOOL w1 = WriteFile(f2, "dupe", 4, &wr, 0);
            SetFilePointer(f2, 0, 0, FILE_BEGIN);
            BOOL r1 = ReadFile(f2, buf, 4, &rd, 0);
            HANDLE m = CreateFileMappingW(f2, 0, PAGE_READONLY, 0, 0, 0), m2 = 0;
            BOOL d2 = m && DuplicateHandle(p, m, p, &m2, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE);
            char *v = m2 ? MapViewOfFile(m2, FILE_MAP_READ, 0, 0, 4) : 0;
            int mv = v && !memcmp(v, "dupe", 4);
            if (v)
                UnmapViewOfFile(v);
            HANDLE pg = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, 4096, 0), pg2 = 0;
            BOOL d3 = pg && DuplicateHandle(p, pg, p, &pg2, 0, FALSE, DUPLICATE_SAME_ACCESS);
            char *pv = pg2 ? MapViewOfFile(pg2, FILE_MAP_WRITE, 0, 0, 0) : 0;
            int pw = pv != 0;
            if (pv) {
                pv[0] = 1;
                UnmapViewOfFile(pv);
            }
            if (pg2)
                CloseHandle(pg2);
            if (pg)
                CloseHandle(pg);
            if (m2)
                CloseHandle(m2);
            CloseHandle(f2);
            if (d1 && w1 && wr == 4 && r1 && rd == 4 && !memcmp(buf, "dupe", 4) && d2 && mv && d3 && pw)
                say("ntm3: files and sections duplicated\n");
            else
                say_num("ntm3: dup", (unsigned long long)d1 << 7 | w1 << 6 | r1 << 5 | (rd == 4) << 4 | d2 << 3 | mv << 2 | d3 << 1 | pw);
        }
        DeleteFileW(t1);
        DeleteFileW(t2);
    }
    DWORD sl = 0, sf = 0;
    BOOL sps = SetProcessShutdownParameters(0x3FF, SHUTDOWN_NORETRY), gps = GetProcessShutdownParameters(&sl, &sf);
    if (sps && gps && sl == 0x3FF && sf == SHUTDOWN_NORETRY)
        say("ntm3: shutdown parameters kept\n");
    IO_COUNTERS ioc;
    BOOL gio = GetProcessIoCounters(GetCurrentProcess(), &ioc);
    if (!gio)                           /* (its counts: Linux's /proc/PID/io, where the kernel keeps them) */
        say_num("ntm3: io counters", (unsigned long long)gio);
    else if (gms && ms.ullTotalPhys && ms.ullAvailPhys && ms.ullTotalPageFile && gst && (fi.dwLowDateTime | fi.dwHighDateTime) &&
        (fk.dwLowDateTime | fk.dwHighDateTime) && me)
        say("ntm3: memory status, system times, the process list\n");
    else {
        say_num("ntm3: memory status", (unsigned long long)gms * 10 + (ms.ullAvailPhys != 0));
        say_num("ntm3: system times", (unsigned long long)gst);
        say_num("ntm3: process list status", (unsigned long long)(ULONG)qs);
        say_num("ntm3: processes", (unsigned long long)procs * 10 + (unsigned long long)me);
    }
    CreateThread(0, 0, spinner, 0, 0, &tid);   /* (still spinning at ExitProcess) */
    Sleep(10);
    say("ntm3: done\n");
    ExitProcess(0);
}
