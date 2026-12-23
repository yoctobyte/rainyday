/* ntwow64 (0200, M1's first step): Wine 11's wow64.dll and wow64cpu.dll load in a 64-bit NOT process, every import
   resolved (the ntdll exports ReactOS's lacks: notext.dll through impfix), and their entry points are there. Also
   notext's RtlWow64GetProcessMachines: a 64-bit process is no WoW64 one. Prints "ntwow64: ok". */
#include <windows.h>
#include <stdio.h>

int main(void)
{
    setvbuf(stdout, 0, _IONBF, 0);
    HMODULE w = LoadLibraryA("wow64.dll");
    printf("ntwow64: wow64.dll %s (%lu)\n", w ? "loaded" : "not loaded", w ? 0ul : GetLastError());
    FARPROC init = w ? GetProcAddress(w, "Wow64LdrpInitialize") : 0, svc = w ? GetProcAddress(w, "Wow64SystemServiceEx") : 0;
    HMODULE cpu = LoadLibraryA("wow64cpu.dll");
    printf("ntwow64: wow64cpu.dll %s (%lu)\n", cpu ? "loaded" : "not loaded", cpu ? 0ul : GetLastError());
    FARPROC sim = cpu ? GetProcAddress(cpu, "BTCpuSimulate") : 0;
    typedef LONG (WINAPI *machines_fn)(HANDLE, USHORT *, USHORT *);
    HMODULE nx = GetModuleHandleA("notext.dll");
    machines_fn m = nx ? (machines_fn)(void *)GetProcAddress(nx, "RtlWow64GetProcessMachines") : 0;
    USHORT cur = 0xFFFF, nat = 0;
    LONG st = m ? m(GetCurrentProcess(), &cur, &nat) : -1;
    printf("ntwow64: Wow64LdrpInitialize %d, Wow64SystemServiceEx %d, BTCpuSimulate %d; machines %#lx: current %#x, native %#x\n",
           init != 0, svc != 0, sim != 0, (unsigned long)st, cur, nat);
    int ok = init && svc && sim && !st && cur == 0 && nat == 0x8664;
    printf("ntwow64: %s\n", ok ? "ok" : "differs");
    return ok ? 0 : 1;
}
