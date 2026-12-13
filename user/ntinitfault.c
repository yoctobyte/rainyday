/* A DLL whose DllMain faults while the process starts (ticket 0138): ntdll's LdrpRunInitializeRoutines catches
   it with its _SEH2_EXCEPT, the load fails (STATUS_DLL_INIT_FAILED, 0xc0000142) and the process ends with that
   status. Its filter is one PSEH's gcc code once broke (stores through the caller's rbp ahead of the frame).
   Built twice by tools/ntinitfault-check.sh: with -DDLL the DLL (ntinitfaultdll.dll), else the program. */
#include <stdio.h>
#include <windows.h>

#ifdef DLL
__declspec(dllexport) int __stdcall NtInitFaultValue(void)
{
    return 42;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)h; (void)r;
    volatile int *volatile p = (volatile int *)(ULONG_PTR)0x10;
    if (why == DLL_PROCESS_ATTACH)
        *p = 1;                         /* (an access violation, writing) */
    return TRUE;
}
#else
__declspec(dllimport) int __stdcall NtInitFaultValue(void);

int main(void)
{
    printf("ntinitfault: ran (should not): %d\n", NtInitFaultValue());
    return 0;
}
#endif
