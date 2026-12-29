/* ntlate: DLLs loaded at run time get their missing imports from the _vista DLLs (impfix.h, 0234: Qt 6's qwindows.dll
   failed with GetDpiForWindow not found in USER32.dll). ntlated.dll is loaded at its own base, ntlatez.dll (the same,
   linked at the exe's base) where there is room: relocated. Each one's dpi() must answer (96 or more). */
#include <windows.h>

static HANDLE out;

static void say(const char *s)
{
    DWORD n;
    WriteFile(out, s, lstrlenA(s), &n, 0);
}

static int one(const char *what, const wchar_t *dll)
{
    HMODULE m = LoadLibraryW(dll);
    char b[160];
    if (!m) {
        wsprintfA(b, "ntlate: %s: not loaded, error %lu\n", what, GetLastError());
        say(b);
        return 0;
    }
    UINT (*f)(void) = (UINT (*)(void))(void *)GetProcAddress(m, "dpi");
    UINT d = f ? f() : 0;
    wsprintfA(b, "ntlate: %s: dpi %u at %p: %s\n", what, d, (void *)m, d >= 96 ? "right" : "wrong");
    say(b);
    return d >= 96;
}

void start(void)
{
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    int ok = one("at base", L"ntlated.dll");
    ok &= one("relocated", L"ntlatez.dll");
    ExitProcess(ok ? 0 : 1);
}
