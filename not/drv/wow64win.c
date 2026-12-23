/* wow64win.dll for NOT's WoW64 (0200): what Wine's wow64.dll loads for the second system-call table, win32k's
   (sdwhwin32: a SYSTEM_SERVICE_TABLE). Empty for now: a 32-bit program's win32k calls fail (STATUS_INVALID_SYSTEM_SERVICE,
   from wow64), its NT calls go. The win32k thunks (ReactOS i386 user32/gdi32's numbers onto NOT's win32k) come next */
#include <windows.h>

typedef struct {
    ULONG_PTR *ServiceTable;
    ULONG_PTR *CounterTable;
    ULONG_PTR ServiceLimit;
    BYTE *ArgumentTable;
} SYSTEM_SERVICE_TABLE;

static ULONG_PTR none[1];
static BYTE noargs[1];
__declspec(dllexport) const SYSTEM_SERVICE_TABLE sdwhwin32 = { none, 0, 0, noargs };

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, void *r) { (void)h; (void)why; (void)r; return TRUE; }
