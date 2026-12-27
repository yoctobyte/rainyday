/* ntjob (0195): a job object with KILL_ON_JOB_CLOSE, as libuv makes for the children it starts: a child of ours
   (this program, "sleep") put in it runs on while the job is open and ends when its last handle closes.
   Prints "ntjob: ok" when both are so. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "sleep")) {
        Sleep(30000);
        return 7;
    }
    HANDLE job = CreateJobObjectW(0, 0);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    memset(&li, 0, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_BREAKAWAY_OK;
    BOOL set = job && SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    char self[MAX_PATH], cmd[MAX_PATH + 16];
    GetModuleFileNameA(0, self, sizeof self);
    snprintf(cmd, sizeof cmd, "\"%s\" sleep", self);
    STARTUPINFOA si = { sizeof si };
    PROCESS_INFORMATION pi;
    BOOL made = CreateProcessA(0, cmd, 0, 0, FALSE, 0, 0, 0, &si, &pi);
    BOOL in = made && AssignProcessToJobObject(job, pi.hProcess);
    HANDLE byid = made ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_INFORMATION, FALSE, pi.dwProcessId) : 0;   /* (Git's waitpid) */
    DWORD before = made ? WaitForSingleObject(pi.hProcess, 300) : 0;
    if (job)
        CloseHandle(job);
    DWORD after = made ? WaitForSingleObject(pi.hProcess, 5000) : 0;
    DWORD code = 0;
    if (made)
        GetExitCodeProcess(pi.hProcess, &code);
    printf("ntjob: job %d, limits %d, child %d, in the job %d, running before the close %s, ended after it %s (code %lu)\n",
           job != 0, set, made, in, before == WAIT_TIMEOUT ? "yes" : "no", after == WAIT_OBJECT_0 ? "yes" : "no",
           (unsigned long)code);
    int ok = job && set && made && in && before == WAIT_TIMEOUT && after == WAIT_OBJECT_0 && code != 7;
    if (made && after != WAIT_OBJECT_0)
        TerminateProcess(pi.hProcess, 1);
    DWORD code2 = 0;
    if (byid && WaitForSingleObject(byid, 5000) == WAIT_OBJECT_0 && GetExitCodeProcess(byid, &code2) && code2 == code)
        printf("ntjob: opened by its id, the same process\n");
    else
        printf("ntjob: opened by its id: %p, code %lu\n", byid, (unsigned long)code2);
    if (byid)
        CloseHandle(byid);
    printf("ntjob: %s\n", ok ? "ok" : "differs");
    return ok ? 0 : 1;
}
