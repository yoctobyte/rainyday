/* nttlsdll.c: a DLL with static TLS (__thread as __declspec(thread): compiled by clang, which makes the MSVC model, gs:0x58
   and _tls_index; linked by mingw's gcc), for user/nttls.c: it is loaded by LoadLibrary after the process and
   its first threads started (ticket 0128, not/reactos/0022). A variable with a value (the template's), one
   zero-filled, and a TLS callback that counts what it is called for. */
#include <windows.h>

__thread int tv = 42;
__thread int tz;
static volatile LONG attach, thread_attach;

static void NTAPI tls_cb(PVOID h, DWORD reason, PVOID r)
{
    (void)h, (void)r;
    if (reason == DLL_PROCESS_ATTACH)
        InterlockedIncrement(&attach);
    else if (reason == DLL_THREAD_ATTACH)
        InterlockedIncrement(&thread_attach);
}
__attribute__((section(".CRT$XLB"), used)) PIMAGE_TLS_CALLBACK nttls_cb = tls_cb;

__declspec(dllexport) int tls_get(int *z)
{
    *z = tz;
    return tv;
}

__declspec(dllexport) void tls_set(int v)
{
    tv = v;
    tz = v + 1;
}

__declspec(dllexport) void tls_callbacks(LONG *a, LONG *t)
{
    *a = attach, *t = thread_attach;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    (void)h, (void)reason, (void)r;
    return TRUE;
}
