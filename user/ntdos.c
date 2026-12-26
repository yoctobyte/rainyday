/* A DOS program started by a Windows one (ticket 0218): CreateProcess of DOSOK.COM (tools/dos-check.sh's: it
   writes "DOS OK:" and its command tail to OUT.TXT) with arguments, waited for; NOT runs it through its DOS runner
   (DOSBox), as 64-bit Windows has no NTVDM. Prints what OUT.TXT holds; "ntdos: ok" when it is the arguments'.
   ntdos CMDLINE EXPECTED [DIR]: another program the same way (tools/win16-check.sh: a Win16 one, through otvdm), in
   DIR (its current directory, OUT.TXT there). */
#include <windows.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    char cmd[512] = "DOSOK.COM hello dos";
    const char *want = "DOS OK: hello dos";
    const char *dir = argc > 3 ? argv[3] : NULL;
    char out[512] = "OUT.TXT";
    if (argc > 2)
        snprintf(cmd, sizeof cmd, "%s", argv[1]), want = argv[2];
    if (dir)
        snprintf(out, sizeof out, "%s/OUT.TXT", dir);
    STARTUPINFOA si = { sizeof si };
    PROCESS_INFORMATION pi;
    DeleteFileA(out);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        printf("ntdos: CreateProcess failed, error %lu\n", GetLastError());
        return 1;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, 90000), code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    printf("ntdos: waited %lu, exit %lu\n", w, code);
    char buf[128] = { 0 };
    DWORD got = 0;
    HANDLE f = CreateFileA(out, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        printf("ntdos: no OUT.TXT (error %lu)\n", GetLastError());
        return 2;
    }
    ReadFile(f, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(f);
    printf("ntdos: OUT.TXT \"%s\"\n", buf);
    if (strcmp(buf, want)) {
        printf("ntdos: wrong\n");
        return 3;
    }
    printf("ntdos: ok\n");
    return 0;
}
