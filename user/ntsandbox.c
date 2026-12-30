/* ntsandbox: what a sandbox launcher asks (Firefox's, 0232; NOT had neither): CreateRestrictedToken
   (NtFilterToken: DISABLE_MAX_PRIVILEGE, a primary token) and QueryInformationJobObject's extended limits (the
   KILL_ON_JOB_CLOSE set). Prints "ntsandbox: restricted token primary, job limits 2000: right" (else wrong) */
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
    return !ok;
}
