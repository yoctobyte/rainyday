/* ntsandbox: what a sandbox launcher asks (Firefox's, 0232; NOT had neither): CreateRestrictedToken
   (NtFilterToken: DISABLE_MAX_PRIVILEGE, a primary token) and QueryInformationJobObject's extended limits (the
   KILL_ON_JOB_CLOSE set), and a thread's impersonation token (SetThreadToken, then OpenThreadToken to check it, as
   Firefox's sandbox does with its child's thread; RevertToSelf: none again).
   Prints "ntsandbox: restricted token primary, job limits 2000: right" and
   "ntsandbox: thread token level 2, after revert 1008: right" (else wrong); and ntdll's NtOpenKeyEx, by name as
   Chromium's sandbox resolves each call it hooks (ReactOS 0094), opening HKLM\\Software: "ntsandbox: NtOpenKeyEx
   found, status 0: right" (not in the exit status: a tree without 0094 lacks it) */
#include <windows.h>
#include <stdio.h>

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
    return !(ok && ok2);
}
