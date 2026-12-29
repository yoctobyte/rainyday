/* ntlated.dll: a DLL loaded at run time whose import ReactOS's user32 lacks (GetDpiForWindow: user32_vista's), as Qt 6's
   qwindows.dll (0234); ntlate.exe loads it at its own base and, a copy linked at the exe's base, relocated */
#include <windows.h>

__declspec(dllexport) UINT dpi(void)
{
    return GetDpiForWindow(GetDesktopWindow());
}

BOOL WINAPI DllMainCRTStartup(HINSTANCE h, DWORD why, void *r)
{
    (void)h, (void)why, (void)r;
    return TRUE;
}
