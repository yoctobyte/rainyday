/* A Win16 program (ticket 0218), built by Open Watcom (tools/win16-check.sh): writes "WIN16_OK" and its command
   line to OUT.TXT in its current directory through KERNEL's _lcreat and _lwrite, then ends. NOT runs it through
   otvdm. */
#include <windows.h>

int PASCAL WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    HFILE f = _lcreat("OUT.TXT", 0);
    (void)inst, (void)prev, (void)show;
    if (f == HFILE_ERROR)
        return 1;
    _lwrite(f, "WIN16_OK", 8);
    if (cmd && *cmd) {
        _lwrite(f, ":", 1);
        _lwrite(f, cmd, lstrlen(cmd));
    }
    _lclose(f);
    return 0;
}
