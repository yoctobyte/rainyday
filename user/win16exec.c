/* A Win16 program that starts a 32-bit one (ticket 0218: what old installers' 16-bit setup stubs do), built by Open
   Watcom (tools/win16-check.sh WIN16_EXEC=1): WinExec runs a 32-bit cmd.exe (CMD32.EXE beside it), which writes
   EXEC.TXT; once that file is there
   (up to 20 s), OUT.TXT in the current directory says "WIN16_EXEC" ("WIN16_NOEXEC n": WinExec's answer n, no file).
   NOT runs it through otvdm. */
#include <windows.h>
#include <stdio.h>

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    UINT r;
    DWORD t0;
    HFILE f;
    int seen = 0;
    char msg[40];
    OFSTRUCT of;
    (void)inst, (void)prev, (void)cmd, (void)show;
    r = WinExec("C:\\w16\\CMD32.EXE /c echo stub> C:\\w16\\EXEC.TXT", SW_HIDE);   /* (a 32-bit cmd.exe beside it, as a
                                                         stub's 32-bit setup: win16-check puts it there) */
    t0 = GetTickCount();
    while (r > 31 && GetTickCount() - t0 < 20000) {
        if (OpenFile("C:\\w16\\EXEC.TXT", &of, OF_EXIST) != HFILE_ERROR) {
            seen = 1;
            break;
        }
        Yield();
    }
    t0 = GetTickCount();                /* (3 s more: otvdm's WINOLDAP task, which watched cmd.exe, ends first. Its
                                           ExitThread holds the Win16 lock; this task's exit at the same moment holds
                                           the loader lock and waits for that: otvdm's own race, ticket 0220) */
    while (seen && GetTickCount() - t0 < 3000)
        Yield();
    if (seen)
        lstrcpy(msg, "WIN16_EXEC");
    else
        sprintf(msg, "WIN16_NOEXEC %u", r);
    f = _lcreat("OUT.TXT", 0);
    if (f == HFILE_ERROR)
        return 1;
    _lwrite(f, msg, lstrlen(msg));
    _lclose(f);
    return 0;
}
