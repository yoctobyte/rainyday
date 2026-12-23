/* A 32-bit Windows program (i386 PE32), 0200's M1: through WoW64 (Wine's wow64.dll and wow64cpu.dll, ReactOS's i386
   ntdll and kernel32 in C:\ReactOS\syswow64) it writes a line, then starts a thread (its own TEB32 and fs: NOT's
   NtWow64Call) that writes another and ends with 42, and ends with 5. No C runtime: kernel32 only.
   Built by clang-cl and lld-link (tools/rulswtest.sh), kernel32's import library by llvm-dlltool */
typedef void *HANDLE;
typedef unsigned long DWORD;
__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
__declspec(dllimport) HANDLE __stdcall CreateThread(void *, DWORD, DWORD (__stdcall *)(void *), void *, DWORD, DWORD *);
__declspec(dllimport) DWORD __stdcall WaitForSingleObject(HANDLE, DWORD);
__declspec(dllimport) int __stdcall GetExitCodeThread(HANDLE, DWORD *);

static void say_n(const char *m, DWORD l)
{
    DWORD n = 0;
    WriteFile(GetStdHandle((DWORD)-11), m, l, &n, 0);
}
#define say(m) say_n(m, sizeof m - 1)   /* (no strlen: no C runtime) */

static DWORD __stdcall worker(void *p)
{
    unsigned self;
    __asm__ volatile("mov %%fs:0x18, %0" : "=r"(self));     /* (its TEB32's Self: not the first thread's) */
    if (self != (unsigned)p)
        say("nthello32: thread ok\n");
    else
        say("nthello32: thread has the first thread's TEB\n");
    return 42;
}

void start(void)
{
    unsigned esp, self;
    __asm__ volatile("mov %%esp, %0" : "=r"(esp));
    __asm__ volatile("mov %%fs:0x18, %0" : "=r"(self));
    say("nthello32: hello from 32-bit\n");
    DWORD code = 0;
    HANDLE t = CreateThread(0, 0, worker, (void *)self, 0, 0);
    if (!t)
        say("nthello32: CreateThread failed\n");
    else if (WaitForSingleObject(t, 10000) || !GetExitCodeThread(t, &code) || code != 42)
        say("nthello32: the thread did not end with 42\n");
    ExitProcess(esp >> 31 ? 2 : 5);    /* (a 32-bit stack, below 2 GiB) */
}
