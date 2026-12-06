/* RULSW M2's test (ticket 0083): a console program importing only
   kernel32 (ReactOS's, unmodified): GetStdHandle, WriteFile, ExitProcess.
   ntdll's loader resolves the imports and runs kernel32's DLL init.
     x86_64-w64-mingw32-gcc -O2 -nostdlib -e start -o nthello.exe nthello.c -lkernel32 */
#include <windows.h>

void start(void)
{
    static const char msg[] = "nthello: hello from kernel32\n";
    DWORD done = 0;
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    BOOL ok = WriteFile(out, msg, sizeof msg - 1, &done, 0);
    ExitProcess(ok && done == sizeof msg - 1 ? 3 : 4);
}
