/* ntfastfail: __fastfail (int 0x29) ends the process with STATUS_STACK_BUFFER_OVERRUN, no handler run, as
   Windows 8's (Rust's abort: Firefox's crashhelper.exe, 0232). A child (this program, "child") sets a vectored
   handler and fails with code 7; the parent checks its exit status.
   Prints "ntfastfail: exit c0000409, handler not run: right" (else wrong) */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static LONG CALLBACK seen(EXCEPTION_POINTERS *e)
{
    printf("ntfastfail: a handler ran (%lx)\n", e->ExceptionRecord->ExceptionCode);
    fflush(stdout);
    ExitProcess(3);
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "child")) {
        AddVectoredExceptionHandler(1, seen);
        __asm__ volatile("mov $7, %%ecx; int $0x29" ::: "ecx", "memory");
        return 2;
    }
    char me[MAX_PATH], cmd[MAX_PATH + 16];
    GetModuleFileNameA(0, me, sizeof me);
    snprintf(cmd, sizeof cmd, "\"%s\" child", me);
    STARTUPINFOA si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(me, cmd, 0, 0, TRUE, 0, 0, 0, &si, &pi)) {
        printf("ntfastfail: CreateProcess %lu: wrong\n", GetLastError());
        return 1;
    }
    WaitForSingleObject(pi.hProcess, 20000);
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    int ok = code == 0xC0000409;
    printf("ntfastfail: exit %lx, handler %s: %s\n", code, code == 3 ? "run" : "not run", ok ? "right" : "wrong");
    return !ok;
}
