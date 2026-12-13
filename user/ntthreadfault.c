/* A DLL whose DllMain faults on DLL_THREAD_ATTACH (ticket 0139): ntdll's LdrpInitializeThread catches it with
   its _SEH2_EXCEPT and the new thread goes on to its routine, as on Windows. With gcc's PSEH that call lies
   outside the try's scope (tools/pseh-check.py OBJ:SRC on ldr/ldrinit.c, try 598), so the thread's start
   ends the process instead. With a real-SEH ntdll (MSVC's, clang-cl's) the handler is found, and the unwind
   must then find its frames inside the TEB's stack limits: the exception's frames go below a new thread's
   4 KiB commit, into kernel32's guard page (0140). Built twice by tools/ntthreadfault-check.sh: with -DDLL the DLL, else the program. */
#include <stdio.h>
#include <windows.h>

#ifdef DLL
__declspec(dllexport) int __stdcall NtThreadFaultValue(void)
{
    return 7;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    volatile int *volatile p = (volatile int *)(ULONG_PTR)0x10;
    (void)h; (void)r;
    if (why == DLL_THREAD_ATTACH)
        *p = 1;                         /* (an access violation, writing) */
    return TRUE;
}
#else
__declspec(dllimport) int __stdcall NtThreadFaultValue(void);

static DWORD WINAPI routine(LPVOID a)
{
    (void)a;
    printf("ntthreadfault: thread ran\n");
    return 5;
}

int main(void)
{
    DWORD code = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("ntthreadfault: value %d\n", NtThreadFaultValue());
    HANDLE t = CreateThread(NULL, 0, routine, NULL, 0, NULL);
    if (!t) {
        printf("ntthreadfault: CreateThread failed %lu\n", GetLastError());
        return 1;
    }
    WaitForSingleObject(t, 10000);
    GetExitCodeThread(t, &code);
    printf("ntthreadfault: thread exit %lu\n", code);
    return 0;
}
#endif
