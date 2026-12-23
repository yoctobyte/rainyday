/* A 32-bit Windows program (i386 PE32), 0200's M1: through WoW64 (Wine's wow64.dll and wow64cpu.dll, ReactOS's i386
   ntdll and kernel32 in C:\ReactOS\syswow64) it writes a line and ends with 5. No C runtime: kernel32 only.
   Built by clang-cl and lld-link (tools/rulswtest.sh), kernel32's import library by llvm-dlltool */
typedef void *HANDLE;
typedef unsigned long DWORD;
__declspec(dllimport) HANDLE __stdcall GetStdHandle(DWORD);
__declspec(dllimport) int __stdcall WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
__declspec(dllimport) void __stdcall ExitProcess(unsigned);

void start(void)
{
    static const char m[] = "nthello32: hello from 32-bit\n";
    DWORD n = 0;
    unsigned esp;
    __asm__ volatile("mov %%esp, %0" : "=r"(esp));
    if (!WriteFile(GetStdHandle((DWORD)-11), m, sizeof m - 1, &n, 0) || n != sizeof m - 1)
        ExitProcess(1);
    ExitProcess(esp >> 31 ? 2 : 5);    /* (a 32-bit stack, below 2 GiB) */
}
