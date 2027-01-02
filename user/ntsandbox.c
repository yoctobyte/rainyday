/* ntsandbox: what a sandbox launcher asks (Firefox's, 0232; NOT had neither): CreateRestrictedToken
   (NtFilterToken: DISABLE_MAX_PRIVILEGE, a primary token) and QueryInformationJobObject's extended limits (the
   KILL_ON_JOB_CLOSE set), and a thread's impersonation token (SetThreadToken, then OpenThreadToken to check it, as
   Firefox's sandbox does with its child's thread; RevertToSelf: none again).
   Prints "ntsandbox: restricted token primary, job limits 2000: right" and
   "ntsandbox: thread token level 2, after revert 1008: right" (else wrong); and ntdll's NtOpenKeyEx, by name as
   Chromium's sandbox resolves each call it hooks (ReactOS 0094), opening HKLM\\Software: "ntsandbox: NtOpenKeyEx
   found, status 0: right" (not in the exit status: a tree without 0094 lacks it); and the Vista calls firefox.exe
   imports from ntdll (0096): "ntsandbox: ntdll's Vista calls: 9 found, run once 1, woken 1 (0), counter rising: right"
   (not in the exit status either) */
#include <windows.h>
#include <stdio.h>

/* ntdll's own Vista and 7 calls that firefox.exe imports (ReactOS 0096: they were ntdll_vista's only), by name: a
   run-once's function called once, an SRW lock exclusive then shared, a condition variable's wait woken by another
   thread, the performance counter */
static void *nt(const char *n) { return (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), n); }
static void (WINAPI *acq_x)(SRWLOCK *), (WINAPI *rel_x)(SRWLOCK *), (WINAPI *wake_all)(CONDITION_VARIABLE *);
static LONG (WINAPI *sleep_srw)(CONDITION_VARIABLE *, SRWLOCK *, LARGE_INTEGER *, ULONG);
static SRWLOCK lk;
static CONDITION_VARIABLE cv;
static volatile LONG flag, runs;
static DWORD WINAPI waker(void *a)
{
    Sleep(100);
    acq_x(&lk);
    flag = 1;
    rel_x(&lk);
    wake_all(&cv);
    return 0;
}
static ULONG WINAPI once_fn(RTL_RUN_ONCE *o, void *p, void **c)
{
    InterlockedIncrement(&runs);
    return 1;
}
static void vista_calls(void)
{
    static const char *names[] = { "RtlAcquireSRWLockExclusive", "RtlAcquireSRWLockShared", "RtlQueryPerformanceCounter",
        "RtlReleaseSRWLockExclusive", "RtlReleaseSRWLockShared", "RtlRunOnceExecuteOnce", "RtlRunOnceInitialize",
        "RtlSleepConditionVariableSRW", "RtlWakeAllConditionVariable" };
    int found = 0;
    for (int i = 0; i < 9; i++)
        found += nt(names[i]) != 0;
    if (found < 9) {
        printf("ntsandbox: ntdll's Vista calls: %d of 9 found: wrong\n", found);
        return;
    }
    void (WINAPI *once_init)(RTL_RUN_ONCE *) = nt("RtlRunOnceInitialize");
    ULONG (WINAPI *once)(RTL_RUN_ONCE *, void *, void *, void **) = nt("RtlRunOnceExecuteOnce");
    void (WINAPI *acq_s)(SRWLOCK *) = nt("RtlAcquireSRWLockShared"), (WINAPI *rel_s)(SRWLOCK *) = nt("RtlReleaseSRWLockShared");
    BOOLEAN (WINAPI *qpc)(LARGE_INTEGER *) = nt("RtlQueryPerformanceCounter");
    acq_x = nt("RtlAcquireSRWLockExclusive"), rel_x = nt("RtlReleaseSRWLockExclusive");
    wake_all = nt("RtlWakeAllConditionVariable"), sleep_srw = nt("RtlSleepConditionVariableSRW");
    RTL_RUN_ONCE o;
    once_init(&o);
    ULONG r1 = once(&o, (void *)once_fn, 0, 0), r2 = once(&o, (void *)once_fn, 0, 0);
    acq_x(&lk); rel_x(&lk); acq_s(&lk); rel_s(&lk);
    HANDLE t = CreateThread(0, 0, waker, 0, 0, 0);
    LARGE_INTEGER to = { .QuadPart = -50000000LL };     /* (5 s) */
    LONG w = 0;
    acq_x(&lk);
    while (!flag && w == 0)
        w = sleep_srw(&cv, &lk, &to, 0);
    rel_x(&lk);
    WaitForSingleObject(t, 5000);
    LARGE_INTEGER a = { 0 }, b = { 0 };
    BOOLEAN q = qpc(&a);
    Sleep(1);
    qpc(&b);
    int ok = r1 == 0 && r2 == 0 && runs == 1 && flag && w == 0 && q && b.QuadPart > a.QuadPart;
    printf("ntsandbox: ntdll's Vista calls: 9 found, run once %ld, woken %ld (%lx), counter %s: %s\n", (long)runs,
           (long)flag, (unsigned long)w, q && b.QuadPart > a.QuadPart ? "rising" : "still", ok ? "right" : "wrong");
}

int main(void)
{
    HANDLE t = 0, r = 0;
    TOKEN_TYPE ty = 0;
    DWORD n = 0;
    BOOL got = OpenProcessToken(GetCurrentProcess(), TOKEN_ALL_ACCESS, &t) &&
               CreateRestrictedToken(t, DISABLE_MAX_PRIVILEGE, 0, 0, 0, 0, 0, 0, &r) &&
               GetTokenInformation(r, TokenType, &ty, sizeof ty, &n);
    HANDLE j = CreateJobObjectW(0, 0);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION e = { 0 }, q = { 0 };
    e.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    BOOL jq = j && SetInformationJobObject(j, JobObjectExtendedLimitInformation, &e, sizeof e) &&
              QueryInformationJobObject(j, JobObjectExtendedLimitInformation, &q, sizeof q, &n);
    int ok = got && ty == TokenPrimary && jq && q.BasicLimitInformation.LimitFlags == 0x2000;
    printf("ntsandbox: restricted token %s, job limits %lx: %s\n", !got ? "refused" : ty == TokenPrimary ? "primary" : "other",
           jq ? q.BasicLimitInformation.LimitFlags : 0xfffffffful, ok ? "right" : "wrong");
    HANDLE imp = 0, back = 0;
    SECURITY_IMPERSONATION_LEVEL lv = 9;
    DWORD after = 0;
    if (got && DuplicateTokenEx(r, TOKEN_ALL_ACCESS, 0, SecurityImpersonation, TokenImpersonation, &imp) &&
        SetThreadToken(0, imp) && OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &back))
        GetTokenInformation(back, TokenImpersonationLevel, &lv, sizeof lv, &n);
    RevertToSelf();
    HANDLE none = 0;
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &none))
        after = GetLastError();
    int ok2 = back && lv == SecurityImpersonation && after == ERROR_NO_TOKEN;
    printf("ntsandbox: thread token level %d, after revert %lu: %s\n", (int)lv, after, ok2 ? "right" : "wrong");
    typedef struct { USHORT Length, MaximumLength; PWSTR Buffer; } US;
    typedef struct { ULONG Length; HANDLE RootDirectory; US *ObjectName; ULONG Attributes; PVOID sd, qos; } OA;
    LONG (NTAPI *openex)(HANDLE *, ACCESS_MASK, OA *, ULONG) =
        (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtOpenKeyEx");
    static WCHAR kn[] = L"\\Registry\\Machine\\Software";
    US name = { sizeof kn - 2, sizeof kn, kn };
    OA oa = { sizeof oa, 0, &name, 0x40 /* OBJ_CASE_INSENSITIVE */, 0, 0 };
    HANDLE k = 0;
    LONG st = openex ? openex(&k, KEY_READ, &oa, 0) : -1;
    printf("ntsandbox: NtOpenKeyEx %s, status %lx: %s\n", openex ? "found" : "missing", (unsigned long)st,
           openex && st == 0 ? "right" : "wrong");
    if (k)
        CloseHandle(k);
    vista_calls();
    return !(ok && ok2);
}
